/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Senkiseki3 DLAA — Replaces FXAA with NVIDIA DLAA (NGX SDK).
 * Features: camera jitter via VS injection, per-object motion vectors,
 *           depth-reprojection velocity compute, debug visualization.
 */

#define ImTextureID ImU64
#define DEBUG_LEVEL_0

#include <array>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <dxgi.h>
#include <windows.h>
#include <winerror.h>
#include <winnt.h>

#include <deps/imgui/imgui.h>
#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../mods/shader.hpp"
#include "../../utils/dlss/debug.hpp"
#include "../../utils/path.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/shader.hpp"
#include "../../utils/state.hpp"
#include "./dlss/dlss.hpp"
#include "./dxbc_patch.hpp"
#include "./fg/fg_proxy.hpp"
#include "./shared.h"

namespace {

ShaderInjectData shader_injection = {
    .dlaa_enabled = 0.f, .dlaa_preset = 0.f,
    .dlaa_jitter_enabled = 0.f,
    .dlaa_force_reset = 0.f, .dlaa_zero_mv = 0.f,
    .dlaa_mv_threshold = 0.f,
    .dlaa_depth_source = 0.f,
    .dlaa_per_object_motion = 0.f,
    .dlaa_velocity_scale = 1.f, .dlaa_debug_view = 0.f,
    .dlaa_debug_scale = 50.f,
    .dlaa_debug_logging = 0.f,
    .dlaa_flag_is_hdr = 0.f, .dlaa_flag_depth_inverted = 1.f,
    .dlaa_flag_auto_exposure = 0.f,
    .jitter_offset_x = 0.f, .jitter_offset_y = 0.f,
    .dlaa_velocity_format = 0.f,
    .dlaa_exclude_effects = 0.f,
    .dlaa_phase0_logging = 0.f,
    .dlaa_phaseb_debug_logging = 0.f,
    .dlaa_hdr_inject = 0.f,
    .dlaa_hdr_float_out = 0.f,
};

static float g_fg_enabled = 0.f;
static float g_fg_proxy_spike = 0.f;
static float g_fg_log_status = 0.f;
static float g_fg_state = 0.f;
static float g_fg_proxy_state = 0.f;
static float g_fg_sl_state = 0.f;
static float g_fg_support_state = 0.f;
static float g_fg_multiplier = 0.f;
static float g_fg_gen_frames = 0.f;
static float g_fg_present_fps = 0.f;
static float g_fg_game_fps = 0.f;
static float g_fg_status_code = 0.f;
static float g_fg_page = 0.f;

static const char* FgStateText() {
  switch ((int)g_fg_state) {
    case 0: return "Off";
    case 1: return "Disabled (requires DLAA + Composite)";
    case 2: return "Initializing";
    case 3: return "Ready";
    case 4: return "Active";
    default: return "Error";
  }
}

static const char* FgProxyStateText() {
  switch ((int)g_fg_proxy_state) {
    case 0: return "Off";
    case 1: return "Initializing";
    case 2: return "Ready";
    default: return "Error";
  }
}

static const char* FgSlStateText() {
  switch ((int)g_fg_sl_state) {
    case 0: return "Not loaded";
    case 1: return "Loading";
    case 2: return "Initialized";
    default: return "Error";
  }
}

static const char* FgSupportStateText() {
  switch ((int)g_fg_support_state) {
    case 0: return "Unknown";
    case 1: return "Unsupported";
    case 2: return "Supported";
    case 3: return "Ready";
    default: return "Active";
  }
}

static const char* FgReasonText() {
  switch ((int)g_fg_status_code) {
    case 0: return "none";
    case 2: return "DLAA must be enabled";
    case 3: return "Composite inject mode required";
    case 20: return "proxy ready, Streamline integration pending";
    case -1: return "DirectX loader unavailable";
    case -2: return "game adapter query failed";
    case -3: return "D3D12 device creation failed";
    case -4: return "proxy command queue creation failed";
    case -5: return "proxy fence creation failed";
    case -6: return "proxy fence event creation failed";
    case -10: return "shared texture creation failed";
    case -11: return "shared handle creation failed";
    case -12: return "D3D12 shared open failed";
    case -13: return "proxy copy setup failed";
    case -14: return "shared sync timeout";
    case -15: return "proxy device removed";
    case -16: return "backbuffer format not supported";
    case -17: return "HDR mod must be off for the proxy spike";
    case -18: return "Present hook install failed";
    default: return "see ReShade.log";
  }
}

static bool FgStatusDraw() {
  ImGui::Text("FG: %s", FgStateText());
  ImGui::Text("Proxy: %s", FgProxyStateText());
  ImGui::Text("Streamline: %s", FgSlStateText());
  ImGui::Text("DLSS FG: %s", FgSupportStateText());
  ImGui::Text("Multiplier: %.1f  Generated: %.0f", (double)g_fg_multiplier,
              (double)g_fg_gen_frames);
  ImGui::Text("Present FPS: %.1f  Game FPS: %.1f", (double)g_fg_present_fps,
              (double)g_fg_game_fps);
  ImGui::Text("Status code: %.0f (%s)", (double)g_fg_status_code, FgReasonText());
  return false;
}

// ── Phase B isolation toggles (addon-side floats, NOT in ShaderInjectData —
// adding fields there would resize the injected cbuffer and break the PS). ──
static float g_phaseb_enabled = 1.f;  // master: run the generic skinned-VS patcher
static float g_phaseb_vel_debug = 0.f;  // velocity-encode debug: 0=normal delta,
                                        // 1..4=encode a RAW NDC component (1=curNDC.x,
                                        // 2=prevNDC.x, 3=curNDC.y, 4=prevNDC.y) so the
                                        // motionBuf readback shows if the injected skin's
                                        // NDC is sane or NaN (restart-gated: read at patch).
static float g_phaseb_vel_full_mv = 1.f;  // FULL-MV (DEFAULT, FIX 1d): the patched VS encodes
                                          // the COMPLETE screen-space motion (prevBone x prevVP -
                                          // curBone x curVP) — the EXACT MV DLAA expects, no
                                          // decomposition. The old object-only default (curVP for
                                          // both skins + the compute adds the object delta onto the
                                          // camera path) has a camera x object cross-term that is
                                          // nonzero under the chase cam, making the per-object MVs
                                          // wrong on a moving camera (character shake). Restart-
                                          // gated (read at shader patch time; compute reads it live
                                          // but must match the baked VS).
static float g_phaseb_vel_frame_dump = 0.f;  // FRAME-BURST diagnostic: when set to N>0, the
                                             // addon decodes the per-object delta (px) at the
                                             // alpha-box center EVERY frame for N frames and
                                             // logs it. The 1/sec motionBuf readback CLASSIFIES
                                             // the delta into bands and its zeroVel band hides
                                             // deltas up to several px — so an oscillating
                                             // per-object delta reads as "clean". The burst
                                             // reveals the exact temporal pattern (real idle
                                             // motion vs stale-prev alternation vs garbage).
static float g_phaseb_burst_frames = 90.f;  // Auto-burst length when the master
                                            // diagnostic toggle (DLAAPhaseBCharMotionDebug)
                                            // arms the burst; default 90 frames (1.5s at 60fps,
                                            // ~0.85s at 107fps). A longer burst (up to 600)
                                            // lets the burst span a reported flicker window
                                            // without restarting the game.
// ROOT-CAUSE FIX 1 (A/B, live): the yellow/purple HSV spots at still are the
// depth-reprojection float round-trip noise on the near character (velScan
// proves max=0.02px, all inside the character alphaBox; fullScan proves the
// per-object motion buffer is EXACTLY zero). When the ViewProjection is
// unchanged, the unproject/reproject is a mathematical identity that only
// injects that noise — so skip it: static velocity becomes exactly 0 at the
// source, no threshold needed.
static float g_phase_static_camera_shortcircuit = 0.f;
// Use the exact per-object delta directly (prevPx = curPxU + objDelta) rather
// than the legacy 12..20px confidence blend. The dedicated carrier's Global
// jitter component is removed in the velocity compute, and sub-0.2px deltas
// are snapped there, so real low-speed character motion now contributes.
static float g_phase_object_delta_direct = 1.f;
// ROOT-CAUSE FIX 3 (A/B, live): STRICT prev-bone snapshot policy. The flashing
// yellow/purple HSV regions are real per-object MVs from parts NOT drawn every
// frame: their stale prev (age 2) produces a MULTI-FRAME accumulated delta that
// intermittently crosses the 12px confidence gate (on/off flashing) and poisons
// DLSS history when it moves. ON = only an EXACTLY-1-frame-old prev is used;
// anything stale is forced to prev=cur (delta 0, camera path). Every-frame
// parts keep their constant real MV; intermittent parts go stable.
static float g_phaseb_strict_prev = 0.f;
static float g_char_motion_debug = 0.f;
static float g_weapon_motion_debug = 0.f;
// Pre-ToneMap DOF depth stabilization (addon-side float, NOT in
// ShaderInjectData for the same reason as the Phase B toggles above): feeds the
// game's DOF blend a temporally stabilized depth instead of the jittered one.
static float g_dof_stable_depth = 1.f;

struct CharacterMotionReport {
  std::shared_mutex mutex;
  std::deque<std::string> lines;
  size_t bytes = 0;
  uint64_t dropped = 0;
};
static CharacterMotionReport g_character_motion_report;
static CharacterMotionReport g_weapon_motion_report;
static std::atomic<uint64_t> g_character_report_generation = 0;

static void MotionReportLog(reshade::log::level level, const char* message) {
  reshade::log::message(level, message);
  const bool weapon_line = strncmp(message, "[DLAA] rigid ", 13) == 0 || strncmp(message, "[DLAA] phaseW", 13) == 0 || strncmp(message, "[DLAA] motionBufFull:", 21) == 0 || strncmp(message, "[DLAA] motionBuf:", 17) == 0 || strncmp(message, "[DLAA] motionBufTiles:", 22) == 0;
  const bool character_line = strncmp(message, "[DLAA] charmv ", 14) == 0 || strncmp(message, "[DLAA] alternate ", 17) == 0 || strncmp(message, "[DLAA] snapshot-missing ", 24) == 0 || (strncmp(message, "[DLAA] bone-slot ", 17) == 0 && strstr(message, " reason=0") == nullptr) || (strncmp(message, "[DLAA] decision ", 16) == 0 && (strstr(message, "result=snapshot-rejected") != nullptr || strstr(message, "result=pixel-shader-patch-failed") != nullptr || strstr(message, "result=render-target-incompatible") != nullptr)) || strncmp(message, "[DLAA] burst ", 13) == 0;
  if ((!weapon_line || g_weapon_motion_debug <= 0.5f) && (!character_line || g_char_motion_debug <= 0.5f)) return;
  auto& report = (weapon_line ? g_weapon_motion_report : g_character_motion_report);
  std::unique_lock lock(report.mutex);
  report.lines.emplace_back(message);
  report.bytes += report.lines.back().size() + 1;
  while (report.bytes > 512u * 1024u && report.lines.size() > 1u) {
    report.bytes -= report.lines.front().size() + 1;
    report.lines.pop_front();
    ++report.dropped;
  }
}

// DLAAPhaseBCharMotionDebug is the MASTER diagnostic toggle: it also enables
// the Phase B prevVP/snapshot diagnostics (which normally need
// DLAAPhaseBDebugLogging) and one automatic velocity burst. This helper is
// that master gate — every per-draw Phase B diag uses it.
static bool PhasebDbgActive() {
  return shader_injection.dlaa_phaseb_debug_logging > 0.5f || g_char_motion_debug > 0.5f;
}
static float g_phaseb_dump = 0.f;     // evidence capture: write patched/original blobs + drawtrace to renodx-dev/dump/phaseb/
// ── Phase E velocity carrier ──
static float g_phasee_enabled = 0.f;  // MASTER GATE: the Phase E PS patcher (patched char PS
                                      // writes o3/SV_TARGET3). NOTE: the "RT2 channel" per-object
                                      // transport was an EXPERIMENT and has been REMOVED on
                                      // purpose — the Phase E carrier is the ONLY supported
                                      // per-object velocity transport now.
// Phase W: rigid object category toggles (weapons vs held items). Both default
// ON and restart-gated (read at create_pipeline / shader patch time). When off,
// that category's rigid VS is NOT patched, so those objects get camera MV only.
static float g_phase_rigid_weapons = 1.f;  // DLAAPhaseWRigidWeapon: weapons/accessories (LightDirForChar)
static float g_phase_rigid_items = 1.f;    // DLAAPhaseWRigidItem: rim-lit held items (books/torches)
static float g_phase_item_dump = 0.f;     // DLAAPhaseWItemDump: dump/log ONLY rigid items (books/torches) for hang isolation.
static float g_phase_depth_consistency = 1.f;      // DLAAPhaseDepthConsistency: prev-depth validation (A+C)
static float g_phase_depth_consistency_eps = 0.01f;    // consistency tolerance in clip-z (0..1)
static float g_phase_depth_consistency_soft = 0.005f;  // soft falloff band (confidence ramp)
static float g_phase_mv_comp = 1.f;
static float g_phase_mv_threshold_object = 0.2f;  // per-object / Prev-Bone motion deadband (px). DLAAMVThreshold now gates
                                                   // ONLY camera (depth-reprojection) MVs; this gates the per-object path.
                                                 // Addon-side (NOT in ShaderInjectData: growing that struct resizes the
                                                 // injected b13 cbuffer and breaks the boot PSs). Consumed only by
                                                 // BuildVelocityPC -> velocity compute params3.x.

// ── Object-depth visibility test (DLAAPhaseObjectDepthTest) ──
// The patched Phase E PS stores the object's clip z/w (the SAME surface depth
// the rasterizer writes to the depth buffer — the game's own packed depth
// o2 = v.z/v.w already derives from TEXCOORD10.zw) into the motion target's
// .z. The velocity compute compares it against the captured scene depth: a
// match means this object IS the visible surface (its MV wins); a mismatch
// means the object is occluded by a later-drawn surface, so the compute falls
// back to the camera (depth-reprojected) MV of whatever is actually visible.
static float g_phase_object_depth_test = 1.f;    // DLAAPhaseObjectDepthTest: master toggle (live)
static float g_phase_object_depth_eps = 0.001f;  // DLAAPhaseObjectDepthEps: epsilon in clip-z space (live)

// ── CPU optimizations (A/B, all live — default OFF = current behavior).
// Each can be enabled independently to measure its CPU saving with DLAA +
// Per-Object motion. All are designed to be behavior-preserving; test each on
// its own against the baseline (all Off). ──
static float g_opt_promote_drawn_only = 0.f;  // OPT 1: CapturePrevBones promotes only snaps drawn this frame
                                              // (an undrawn snap's cur is byte-identical to its last capture, so
                                              // copying it to prev is a no-op).
static float g_opt_bind_capture_only = 0.f;   // OPT 2: MaybeBindPatchedVs runs the per-instance prev-bone capture
                                              // only on draws whose PS actually consumes the velocity encode
                                              // (velocity-compatible G-buffer packer); other patched draws bind the
                                              // identity placeholder (the encode is dropped there anyway).
static float g_opt_depth_cache = 0.f;         // OPT 4: cache the _Globals buffer size at upload time (skips
                                              // get_resource_desc per draw) and skip the depth-writer OM query when
                                              // no depth-stencil is bound on the last OM bind.
static float g_opt_shared_state = 0.f;        // OPT 5: query GetCurrentState ONCE per draw (draw hook) and reuse the
                                              // VS/PS hashes across all per-draw helpers instead of ~6 state queries.
static float g_opt_desc_cache = 0.f;          // OPT 6: OnPushDescriptorsCapture caches view handles already classified
                                              // as "not a depth resource" so repeated t0/t1 pushes skip the
                                              // get_resource_from_view + get_resource_desc lookups.
static float g_opt_rec_map = 0.f;            // OPT 7: FindGlobalsRec uses an index map (handle -> rec) instead of a
                                              // linear scan over up to 128 _Globals buffer records per lookup.

// ── CPU optimizations round 2 (DLAA-mode only, all behavior-preserving
// unless noted). Each is independently toggleable. ──
static float g_opt_jitter_write_skip = 1.f;  // OPT 8: skip the draw-time 64-byte _Globals jitter
                                             // update_buffer_region when the buffer has not been
                                             // re-uploaded since our last write this frame. upload_seq
                                             // is bumped by every captured _Globals upload and by a
                                             // Map/Unmap of a tracked buffer, so a re-upload always
                                             // invalidates the skip; the bytes skipped are byte-identical.
static float g_opt_color_cache = 1.f;        // OPT 10: cache view -> resource for the t0 color capture in
                                             // OnPushDescriptorsCapture (a view maps to one immutable
                                             // resource; entries are erased on destroy_resource_view).
static float g_opt_rt_cache = 1.f;           // OPT 12: OnBindRenderTargets only resolves RTV0's resource
                                             // when the view handle changes (invalidated on view destroy).
static float g_opt_ps_twin_track = 0.f;      // OPT 13 (A/B, default OFF): track whether the game rebound
                                             // its PS since our Phase E twin swap (bind_pipeline event), so
                                             // Ensure/RestorePhaseEPixelShader skip PSGetShader in steady
                                             // state. Falls back to the proven query path on any doubt.
static float g_opt_motion_rtv_cache = 1.f;   // OPT 14: MaybeAppendMotionRtvStrict caches the live three-RTV
                                             // G-buffer compatibility verdict (RTV descriptors are immutable)
                                             // instead of re-querying descs/resources every character draw.

// ── CPU profiler (DLAACpuProfile, default off, DLAA mode only) ──
// Per-site QueryPerformanceCounter accumulators copied into a 30-frame ring at
// present; the settings panel copies the report to the clipboard. The scoped
// timer costs two predictable branches when the toggle is off.
static float g_cpu_profile = 0.f;
enum CpuProfileSite : uint32_t {
  kCpuDrawHook = 0u,
  kCpuRestoreBinds,
  kCpuWriteGlobalsVp,
  kCpuBindPatchedVs,
  kCpuBindRigidVs,
  kCpuMotionRtv,
  kCpuPushDescriptors,
  kCpuBindRenderTargets,
  kCpuUpdateBufferRegion,
  kCpuRunDlaa,
  kCpuPresent,
  kCpuDrawState,
  kCpuDrawDiag,
  kCpuEffectMask,
  kCpuDofTrigger,
  kCpuBvsQuery,
  kCpuBvsSnap,
  kCpuBvsCapture,
  kCpuBvsOwn,
  kCpuBvsAlt,
  kCpuBvsBind,
  kCpuBufBone,
  kCpuBufJitter,
  kCpuPrevBones,
  kCpuSiteCount,
};
static const char* const kCpuProfileNames[kCpuSiteCount] = {
    "draw", "restore", "vp-write", "bind-vs", "bind-rigid", "motion-rtv",
    "push-desc", "bind-rt", "buf-update", "run-dlaa", "present",
    "state", "diag", "effect-mask", "dof-trigger",
    "bvs-query", "bvs-snap", "bvs-capture", "bvs-own", "bvs-alt", "bvs-bind",
    "buf-bone", "buf-jitter", "prev-bones"};
// -1 = top level; otherwise the parent site. Used for indentation and the
// "(other)" row only.
static const int8_t kCpuProfileParent[kCpuSiteCount] = {
    -1, kCpuDrawHook, kCpuDrawHook, kCpuDrawHook, kCpuDrawHook, kCpuDrawHook,
    -1, -1, -1, -1, -1,
    kCpuDrawHook, kCpuDrawHook, kCpuDrawHook, kCpuDrawHook,
    kCpuBindPatchedVs, kCpuBindPatchedVs, kCpuBindPatchedVs,
    kCpuBindPatchedVs, kCpuBindPatchedVs, kCpuBindPatchedVs,
    kCpuUpdateBufferRegion, kCpuUpdateBufferRegion,
    kCpuPresent,
};
constexpr uint32_t kCpuProfileFrames = 30u;
struct CpuProfileFrame {
  uint64_t ticks[kCpuSiteCount] = {};
  uint32_t calls[kCpuSiteCount] = {};
  uint64_t max_call[kCpuSiteCount] = {};
  uint64_t frame_ticks = 0u;
};
struct CpuProfileState {
  std::atomic<uint64_t> ticks[kCpuSiteCount] = {};
  std::atomic<uint32_t> calls[kCpuSiteCount] = {};
  std::atomic<uint64_t> max_call[kCpuSiteCount] = {};
  CpuProfileFrame ring[kCpuProfileFrames] = {};
  uint32_t write_index = 0u;
  uint32_t filled = 0u;
  uint64_t last_present = 0u;
};
static CpuProfileState g_cpu_profile_state;

static inline bool CpuProfileActive() {
  return g_cpu_profile > 0.5f && shader_injection.dlaa_enabled > 1.5f;
}
static inline uint64_t CpuNow() {
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return static_cast<uint64_t>(v.QuadPart);
}
static inline uint64_t CpuFrequency() {
  static const uint64_t freq = [] {
    LARGE_INTEGER v;
    QueryPerformanceFrequency(&v);
    return static_cast<uint64_t>(v.QuadPart);
  }();
  return freq;
}
struct ScopedCpuTimer {
  uint64_t start;
  CpuProfileSite site;
  explicit ScopedCpuTimer(CpuProfileSite s) : site(s) {
    start = CpuProfileActive() ? CpuNow() : 0u;
  }
  ~ScopedCpuTimer() { Stop(); }
  void Stop() {
    if (start == 0u) return;
    const uint64_t dt = CpuNow() - start;
    start = 0u;
    auto& state = g_cpu_profile_state;
    state.ticks[site].fetch_add(dt, std::memory_order_relaxed);
    state.calls[site].fetch_add(1u, std::memory_order_relaxed);
    if (dt > state.max_call[site].load(std::memory_order_relaxed)) {
      state.max_call[site].store(dt, std::memory_order_relaxed);
    }
  }
};
static void CpuProfileEndFrame() {
  auto& state = g_cpu_profile_state;
  if (!CpuProfileActive()) {
    // Reset so a later enable starts clean.
    for (uint32_t i = 0u; i < kCpuSiteCount; ++i) {
      state.ticks[i].store(0u, std::memory_order_relaxed);
      state.calls[i].store(0u, std::memory_order_relaxed);
      state.max_call[i].store(0u, std::memory_order_relaxed);
    }
    state.write_index = 0u;
    state.filled = 0u;
    state.last_present = 0u;
    return;
  }
  const uint64_t now = CpuNow();
  CpuProfileFrame& frame = state.ring[state.write_index];
  for (uint32_t i = 0u; i < kCpuSiteCount; ++i) {
    frame.ticks[i] = state.ticks[i].exchange(0u, std::memory_order_relaxed);
    frame.calls[i] = state.calls[i].exchange(0u, std::memory_order_relaxed);
    frame.max_call[i] = state.max_call[i].exchange(0u, std::memory_order_relaxed);
  }
  frame.frame_ticks = (state.last_present != 0u && now > state.last_present) ? (now - state.last_present) : 0u;
  state.last_present = now;
  state.write_index = (state.write_index + 1u) % kCpuProfileFrames;
  if (state.filled < kCpuProfileFrames) {
    ++state.filled;
  }
}

// ── DLAA deployment diagnostics ─────────────────────────────────────────────
// A single reason code names the FIRST gate that blocked DLAA deployment in the
// current frame; the edge logs and the 1 Hz status line report it plus every
// input identity, so "why didn't DLAA deploy?" is answerable from one log line.
enum DlaaDeployReason : uint32_t {
  kDlaaReasonOk = 0u,
  kDlaaReasonNoEntry,          // neither FXAA nor final_blending on_draw fired
  kDlaaReasonMissingColorSrv,  // captured_color_srv never captured
  kDlaaReasonMissingDepthSrv,  // captured_depth_srv never captured
  kDlaaReasonMissingVpSource,  // no scene-geometry VS b0 AND no upload VP captured
  kDlaaReasonMissingRtv0,      // no render-target bind captured RTV0
  kDlaaReasonNgxUnsupported,   // NGX reports DLAA unsupported
  kDlaaReasonNgxInitFailed,    // NGX init failed / not initialized
  kDlaaReasonNgxFeatureFailed, // DLSS feature creation failed (latched)
  kDlaaReasonNgxEvalFailed,    // NGX evaluate failed (latched until input changes)
  kDlaaReasonNgxOutputFailed,  // NGX output texture creation failed
  kDlaaReasonEvalFalse,        // EvaluateDLSS returned false (other)
  kDlaaReasonVelPipelineFailed,
  kDlaaReasonEffectMaskFailed,
  kDlaaReasonMotionTargetFailed,
  kDlaaReasonPrevDepthFailed,
  kDlaaReasonMatricesInvalid,
  kDlaaReasonNullDescriptor,
  kDlaaReasonCount,
};
static const char* const kDlaaReasonNames[kDlaaReasonCount] = {
    "ok", "no-entry-point", "missing-color-srv", "missing-depth-srv",
    "missing-vp-source", "missing-rtv0", "ngx-unsupported", "ngx-init-failed",
    "ngx-feature-failed", "ngx-eval-failed", "ngx-output-failed", "eval-false",
    "velocity-pipeline-failed", "effect-mask-failed", "motion-target-failed",
    "prev-depth-failed", "matrices-invalid", "null-descriptor"};
static const char* DlaaReasonName(uint32_t reason) {
  return reason < kDlaaReasonCount ? kDlaaReasonNames[reason] : "unknown";
}
// Depth-candidate rejection classification for the capture diagnostics.
static const char* DlaaDepthRejectName(uint32_t reject) {
  switch (reject) {
    case 1: return "not-depth-format";
    case 2: return "dims!=swapchain";
    case 3: return "depth-source-gate";
    case 4: return "linear-fallback-already-used";
    default: return "none";
  }
}

struct DlaaDeployDiag {
  uint32_t reason = kDlaaReasonOk;
  char detail[128] = {};
  // Per-present counters (reset at present after the edge/status evaluation).
  uint32_t final_entry = 0u;   // OnBeforeFinalBlendingDraw calls (AA=DLAA, HDR path)
  uint32_t dof_entry = 0u;     // DLSS evals at the DOF FocusBuffer producer (Pre-ToneMap)
  uint32_t fxaa_entry = 0u;    // OnBeforeFxaaDraw calls (AA=DLAA)
  uint32_t run_calls = 0u;     // RunDLAA invocations
  uint32_t eval_ok = 0u;       // successful RunDLAA (eval or debug output bound)
  uint32_t eval_fail = 0u;     // failed EvaluateDLSS
  uint32_t bone_root_cpu = 0u; // bone roots served from the CPU upload copy
  uint32_t bone_root_gpu = 0u; // bone roots served from the GPU readback
  uint32_t presents_without_entry = 0u;
  uint32_t last_dof_ps = 0u;   // PS hash of the last DOF producer that triggered
  uint32_t last_dof_slot = 0u; // scene-color slot used at that producer
  // Last-present copies for the ImGui row (counters are reset before ImGui draws).
  uint32_t final_entry_last = 0u, dof_entry_last = 0u, fxaa_entry_last = 0u, run_calls_last = 0u;
  uint32_t eval_ok_last = 0u, eval_fail_last = 0u;
  uint32_t bone_root_cpu_last = 0u, bone_root_gpu_last = 0u;
  // Deploy edge tracking.
  bool deploy_active = false;
  uint32_t last_logged_reason = kDlaaReasonOk;
  uint32_t last_deploy_entry = 0u;  // 1=final_blending, 2=FXAA
  // Log cadence.
  std::chrono::steady_clock::time_point last_log_time{};
  std::chrono::steady_clock::time_point last_reason_log_time{};
  // Capture diagnostics (last seen candidates).
  uint32_t last_t0_ps_hash = 0u;
  uint32_t last_b0_vs_hash = 0u;
  bool last_b0_vs_tracked = false;
  int last_depth_fmt = 0;
  uint32_t last_depth_w = 0u, last_depth_h = 0u;
  uint32_t last_depth_binding = 0u;
  uint32_t last_depth_reject = 0u;
  uint32_t rtv0_capture_frame = 0u;
  // Robustness diagnostics: captures cleared by destroy_resource/view.
  uint32_t capture_invalidations = 0u;
};

// ── Descriptor table helpers ──
// Sized for the velocity compute layout: 8 descriptor tables (s0, b13, t0,
// t1, u0, t2, t3-history SRV, u1-history UAV) + push constants. The velocity
// compute is the ONLY user of DTSet, so this is its table count.
constexpr uint32_t kTableParamCount = 7u;
using DTSet = std::array<reshade::api::descriptor_table, kTableParamCount>;

static void FreeTables(reshade::api::device* dev, DTSet& t) {
  for (auto& tb : t) { if (tb.handle) { dev->free_descriptor_table(tb); tb = {}; } }
}

// ── Log dedup / rate limiting ─────────────────────────────────────────────
// Hot diagnostics used to spam ReShade.log: per-draw/per-upload lines replay
// on every device re-create, and under a crash loop the whole frame sequence
// logs again and again. All high-frequency sites go through LogThrottled
// instead of raw log::message:
//   * the first `first` occurrences are logged verbatim (context matters);
//   * afterwards at most one line per `interval` occurrences, each annotated
//     with how many repeats were suppressed since the last emit ("(+N suppressed)");
//     interval == 0 disables the periodic re-log (hard cap at `first`).
// `key` is a compile-time site string so call sites never collide. State is
// process-global (survives device re-creates), so each process's output per
// site stays bounded no matter how often the GPU/device resets.
struct LogThrottleState {
  uint32_t count = 0;
  uint32_t last_emit = 0;
  uint32_t suppressed = 0;
};
static void LogThrottled(const char* key, reshade::log::level level,
                         uint32_t first, uint32_t interval, const char* fmt, ...) {
  static std::mutex mtx;
  static std::unordered_map<std::string, LogThrottleState> state;
  static uint64_t generation = 0;
  bool emit;
  uint32_t suppressed = 0u;
  {
    std::lock_guard<std::mutex> lock(mtx);
    const uint64_t current_generation = g_character_report_generation.load();
    if (generation != current_generation) {
      state.clear();
      generation = current_generation;
    }
    auto& t = state[key];
    ++t.count;
    emit = (t.count <= first) || (interval > 0u && (t.count - t.last_emit) >= interval);
    if (!emit) {
      ++t.suppressed;
      return;
    }
    suppressed = t.suppressed;
    t.suppressed = 0u;
    t.last_emit = t.count;
  }
  char buf[512];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  if (suppressed != 0u) {
    size_t n = strlen(buf);
    snprintf(buf + n, sizeof(buf) - n, " (+%u suppressed)", suppressed);
  }
  MotionReportLog(level, buf);
}

// Content-aware throttle key: `site` + the DISTINCT draw/state content, so the
// FIRST occurrence of every distinct draw (its vs/ps/rtv-count, bind slots, or
// OM state) is ALWAYS logged verbatim — that's the important info — and only
// IDENTICAL repeats are rate-limited. A state change (different VS/PS/RT count,
// or a bind that flips OK->OTHER/NULL) is a new key and logs immediately, so
// throttling can never hide a transition. Used by the Phase B / motion sites.
static std::string ThrottleKey(const char* site, uint32_t a = 0u, uint32_t b = 0u,
                               uint32_t c = 0u, uint32_t d = 0u) {
  char buf[96];
  snprintf(buf, sizeof(buf), "%s|%08X|%08X|%u|%u", site, a, b, c, d);
  return std::string(buf);
}
static std::string ThrottleKeyStr(const char* site, const char* content) {
  std::string key = site;
  key += "|";
  key += content;
  return key;
}

// ── Per-device state ──
struct __declspec(uuid("b1a2c3d4-e5f6-7890-abcd-ef1234567890")) DeviceData {
  reshade::api::resource velocity_texture = {};
  reshade::api::resource_view velocity_srv = {};
  reshade::api::resource_view velocity_uav = {};
  reshade::api::format velocity_format = {};  // r16g16_float / r32g32_float (A/B toggle)
  reshade::api::pipeline_layout velocity_layout = {};
  reshade::api::pipeline velocity_pipeline = {};
  DTSet velocity_tables = {};

  // Effect/particle exclusion mask (invalid-MV opt-out for DLAA)
  reshade::api::resource effect_mask_texture = {};
  reshade::api::resource_view effect_mask_srv = {};
  reshade::api::resource_view effect_mask_rtv = {};
  reshade::api::resource_view last_rtvs[8] = {};  // last bound RT set (for mask re-bind)
  uint32_t last_rtv_count = 0;
  reshade::api::resource_view last_dsv = {};
  bool effect_mask_cleared_this_frame = false;

  // Per-object motion target (r32g32b32a32_float): the dedicated Phase E motion
  // RTV. The patched PS (PatchPerObjectPixelShader, existing_velocity_carrier)
  // writes o3 = (prevNDC-curNDC, 0, 1) here, so the game's RT2 packed-depth
  // channel is never touched. Also serves as the velocity-compute dummy
  // descriptor in camera-only mode.
  reshade::api::resource motion_texture = {};
  reshade::api::resource_view motion_srv = {};
  reshade::api::resource_view motion_rtv = {};
  bool motion_cleared_this_frame = false;
  // True only while Phase E has appended motion_rtv at OM slot 3. The next
  // unrelated draw restores the game's exact three-RT set before it runs.
  bool motion_rtv_appended = false;
  // OPT 14: last validated/rejected live three-RTV G-buffer set and the motion
  // target it was checked against. RTV descriptors are immutable, so the
  // verdict can be reused until the set or the target changes; entries are
  // invalidated when one of the cached views is destroyed.
  ID3D11RenderTargetView* motion_compat_rtvs[3] = {};
  ID3D11RenderTargetView* motion_compat_target = nullptr;
  bool motion_compat_result = false;
  bool motion_compat_valid = false;

  // ── Generic DXBC patcher (Phase B): per-object MVs WITHOUT per-shader HLSL ──
  // On create_pipeline we run PatchSkinnedVertexShader on any skinned VS that
  // has no hand-written replacement. The patched VS re-skins with a prev-bone
  // SRV (t#) and multiplies by the addon's prevVP cbuffer (b#), emitting
  // prevClip to a new TEXCOORD. The slots are chosen per-shader (free ones), so
  // we record them here and look them up at draw time by the patched hash.
  struct PatchedVsInfo {
    uint32_t new_hash = 0u;          // CRC32 of the bytecode the pipeline now holds
    uint32_t prev_vp_cb_slot = 1u;   // prevVP cbuffer slot (dcl_constantbuffer cb#[4])
    uint32_t prev_bone_t_slot = 1u;  // prev-bone StructuredBuffer SRV slot
    uint32_t bone_game_slot = 0u;    // game's own bone StructuredBuffer slot (usually t0)
    uint32_t texcoord_index = 5u;    // prevClip TEXCOORD semantic index
    uint32_t output_reg = 0u;        // prevClip output register
    bool emits_velocity = false;     // true: this patched VS emitted the raw prevNDC-curNDC
                                     // delta into TEXCOORD10.xy (the Phase E carrier).
    uint32_t prev_world_cb_slot = 1u; // rigid: prev-World cbuffer slot (dcl_constantbuffer cb#)
    uint32_t world_cb_element = 44u;  // rigid: _Globals element of World (c44)
    bool is_rigid = false;            // true: rigid (weapon) patch vs skinned patch
  bool is_rigid_item = false;        // true: rigid "item" category (books/torches), not weapon
  };
  // Original OR patched hash -> info, used at draw time. renodx's shader
  // tracking reports the GAME'S ORIGINAL hash for a replaced pipeline (its
  // PipelineShaderDetails reverts replaced shaders to their original identity),
  // so a map keyed only by the patched hash always misses at draw time. Key by
  // BOTH so the draw-time lookup (MaybeBindPatchedVs / MaybeBindPatchedRigidVs
  // / MaybeAppendMotionRtvStrict) matches whatever GetCurrentVertexShaderHash
  // returns.
  std::unordered_map<uint32_t, PatchedVsInfo> patched_vs_by_hash;
  // Skip-guard at create_pipeline: only the NEW (patched-blob) hashes are
  // recorded. A re-fire carrying our patched blob (CreateInputLayout) is
  // skipped; a re-creation of an ORIGINAL blob is ALWAYS re-patched — D3D11
  // games create the same VS bytecode many times, and the old guard (which
  // also recorded originals) left unpatched pipelines that most character
  // draws actually bound (the "only 3 VSs contribute" bug).
  std::unordered_set<uint32_t> patched_vs_new_hashes;
  // Phase E candidates are classified generically at PS creation, but their
  // bytecode is NOT replaced there: the same material PS can execute with a
  // non-character VS. A patched twin is created and bound lazily only on an
  // actual patched-VS + compatible-three-RT draw.
  struct PhaseEPixelShaderInfo {
    std::vector<std::byte> original_bytecode;
    std::vector<std::byte> patched_bytecode;
    ID3D11PixelShader* native_patched = nullptr;
    uint32_t patched_hash = 0u;
    bool patch_failed = false;
  };
  std::unordered_map<uint32_t, PhaseEPixelShaderInfo> phasee_ps_candidates;
  // The native original is AddRef'd while its patched twin is bound. This lets
  // the next non-eligible draw restore exactly the game's PS without relying
  // on ReShade's pipeline-state cache (the native bind is intentionally local).
  ID3D11PixelShader* phasee_active_original_ps = nullptr;
  ID3D11PixelShader* phasee_active_patched_ps = nullptr;
  uint32_t phasee_active_ps_hash = 0u;
  // OPT 13 (A/B): true while we believe our last PSSetShader(patched) is still
  // the bound PS (no game pixel-pipeline bind observed since). Lets Ensure/
  // RestorePhaseEPixelShader skip PSGetShader in steady state.
  bool phasee_twin_binding_intact = false;
  // Legacy trace set. Phase E no longer means "patched at creation".
  std::unordered_set<uint32_t> patched_ps_hashes;
  // Dynamic 64-byte native cbuffer holding prev_view_proj (the unjittered
  // previous-frame ViewProjection), bound to patched VSs' prevVP slot at draw.
  ID3D11Buffer* prev_vp_cb = nullptr;
  // Addon-owned stride-64 StructuredBuffer (identity placeholder) bound to
  // patched VSs' prev-bone t# slot at draw. We bind OUR buffer — never the
  // game's slot-0 VS SRV (for some passes slot 0 is a texture, and feeding a
  // texture to ld_structured t#,64 is a descriptor-kind mismatch that TDRs).
  ID3D11Buffer* prev_bones_buffer = nullptr;
  ID3D11ShaderResourceView* prev_bones_srv = nullptr;

  // ── Phase D: per-instance prev-bone snapshots (real per-object MVs) ──
  // The game uploads a per-character bone StructuredBuffer (stride 64) at VS t0
  // every frame. For each CHARACTER INSTANCE we keep an addon-owned cur/prev
  // pair. At DRAW TIME (when the game has JUST bound this frame's bone buffer
  // at its t0 slot) we CopyResource(game buffer -> cur), and the patched VS
  // binds PREV (cur promoted to prev at present), so it re-skins with the
  // PREVIOUS frame's bones -> prevClip reflects real animation/limb motion.
  //
  // Keyed by CHARACTER INSTANCE (per-object b0 cbuffer handle + VB slot0
  // handle), NOT by VS hash — a single VS is SHARED across many characters
  // (eyeballs, skin, clothing), so a shader key would mix their bones. And NOT
  // by the bone-buffer handle: the game rotates a RING of bone buffers (frame N
  // writes buffer[N%4]), so a handle-keyed twin is 3-4 frames stale. Capturing
  // at draw time keyed by the stable instance is ring-agnostic.
  // Number of prev-bone SRV slots per skinned snapshot (nearest-root-bone
  // selection). MUST equal kBoneSlots in dxbc_patch.hpp.
  static constexpr uint32_t kBoneSlots = 4u;
  struct BoneSlotMeta {
    uint64_t owner = 0u;
    uint64_t bone = 0u;
    uint64_t frame = 0u;
    uint64_t seq = 0u;
    uint64_t serial = 0u;
    float root[16] = {};   // first 64 bytes (root transform) of the captured bones
    bool root_valid = false;
  };
  struct PrevBoneSnap {
    ID3D11Buffer* cur_buffer[kBoneSlots] = {};  // addon-owned structured buffers (this frame's bones)
    ID3D11ShaderResourceView* cur_srv[kBoneSlots] = {};
    ID3D11Buffer* prev_buffer[kBoneSlots] = {};  // addon-owned structured buffers (prev frame's bones)
    ID3D11ShaderResourceView* prev_srv[kBoneSlots] = {};
    BoneSlotMeta slot_meta[kBoneSlots] = {};
    BoneSlotMeta prev_meta[kBoneSlots] = {};
    uint64_t serial = 0u;
    uint64_t cap_seq = 0u;
    uint32_t size = 0u;                   // byte size (== game bone buffer)
    uint32_t rr = 0u;                     // round-robin capture cursor (reset at present)
    uint64_t last_draw_frame = 0u;        // frame of the last draw-time capture
    uint64_t prev_capture_frame = 0u;     // frame the CURRENT prev_buffer content was captured (freshness)
    uint64_t charmv_last_log_frame = 0u;  // frame of the last charmv log line (charmv steady-state throttle)
    uint64_t mesh_b0 = 0u;
    uint64_t mesh_vb = 0u;
    uint32_t mesh_stride = 0u;
    uint32_t mesh_offset = 0u;
    // OPT 1: set at the draw-time cur capture, cleared at present after the
    // promote. Lets CapturePrevBones promote exactly the snaps drawn this
    // present cycle WITHOUT comparing frame counters (d->frame_index advances
    // inside RunDLAA before present, so a counter comparison always fails).
    bool drawn_since_last_present = false;
  };
  std::unordered_map<uint64_t, PrevBoneSnap> prev_bone_snaps;  // key = instance composite
  // Same-mesh ownership index: the snaps in each mesh group that hold a slot
  // owned by the previous frame. Rebuilt lazily once per frame and kept exact
  // by the draw-time group move, so the own check and the alternate path avoid
  // an O(all snaps) scan.
  struct MeshGroupKey {
    uint64_t b0 = 0u;
    uint64_t vb = 0u;
    uint32_t stride = 0u;
    uint32_t offset = 0u;
    uint32_t size = 0u;
    bool operator==(const MeshGroupKey& other) const {
      return b0 == other.b0 && vb == other.vb && stride == other.stride && offset == other.offset &&
             size == other.size;
    }
  };
  struct MeshGroupHash {
    size_t operator()(const MeshGroupKey& group) const {
      uint64_t hash = 0x9e3779b97f4a7c15ull ^ group.b0;
      hash = (hash ^ group.vb) * 0xff51afd7ed558ccdull;
      hash = (hash ^ ((static_cast<uint64_t>(group.stride) << 32u) | group.offset)) * 0xc4ceb9fe1a85ec53ull;
      hash ^= static_cast<uint64_t>(group.size) ^ (hash >> 33u);
      return static_cast<size_t>(hash);
    }
  };
  // Key + live pointer of each mesh group's qualifying snaps. Element pointers
  // stay valid across inserts (unordered_map does not move elements); every
  // erase sets bone_group_index_dirty, forcing a rebuild before the next use.
  std::unordered_map<MeshGroupKey, std::vector<std::pair<uint64_t, PrevBoneSnap*>>, MeshGroupHash>
      bone_group_qualified;
  uint64_t bone_group_index_frame = UINT64_MAX;
  bool bone_group_index_dirty = true;
  // Root transform (first 64 bytes) of the game's stride-64 bone buffers as the
  // game uploaded it on the CPU, keyed by buffer handle. Erased on any GPU write
  // into the buffer; bone_root_pending_map holds a Map pointer until its Unmap.
  std::unordered_map<uint64_t, std::array<float, 16>> bone_root_cache;
  std::unordered_map<uint64_t, void*> bone_root_pending_map;
  uint64_t bone_snap_serial = 0u;
  bool skinned_po_motion_valid = true;
  senkiseki3::fg::FgRuntime fg;
  ID3D11ShaderResourceView* last_bound_bone_srv[kBoneSlots] = {};  // our bound SRVs (is-ours check)
  bool bound_real_prev_bones = false;                              // this draw bound a real per-instance snapshot (vs identity)

  // ── Phase W: per-instance prev-World snapshots (rigid weapon/object path) ──
  // The weapon's per-object motion is its World matrix (b0 c44..c47). At draw time
  // we copy the game's CURRENT World (64 bytes) into the instance's cur cbuffer;
  // the patched VS binds prev (promoted at present) so prevClip = prevWorld x prevVP.
  // Keyed by (b0 cbuffer + VB0) with the low 16 bits masked (the game rotates a
  // ring of per-object buffers — same collapse the bone path needs).
  //
  // Same-mesh rigid instances SHARE one (b0, vb0) pair (the game rewrites World
  // c44 per draw), so a single cur/prev twin mixes every instance's prev. Instead
  // we keep K round-robin cur slots captured per draw; at present all K are
  // promoted, and the patched VS selects the prev whose translation is nearest
  // its own cur World translation (computed on GPU in the injected code).
  // Number of prev-World slots per rigid snapshot (nearest-translation selection).
  // MUST equal kRigidWorldSlots in dxbc_patch.hpp.
  static constexpr uint32_t kRigidPrevWorldSlots = 4u;
  struct PrevWorldSnap {
    ID3D11Buffer* cur_buffer[kRigidPrevWorldSlots] = {};
    ID3D11Buffer* prev_buffer[kRigidPrevWorldSlots] = {};
    uint32_t size = 0u;                    // byte size (== the game's b0)
    uint32_t rr = 0u;                      // draws this frame (slot = rr % K); reset at present
    uint32_t prev_draws = 0u;              // draws in the last promoted frame (> K = ambiguous many-instance mesh)
    uint64_t last_draw_frame = 0u;
    uint64_t prev_capture_frame = 0u;
    bool drawn_since_last_present = false;
  };
  std::unordered_map<uint64_t, PrevWorldSnap> prev_world_snaps;
  ID3D11Buffer* prev_world_identity_cb = nullptr;  // 64B identity placeholder (always-bind safety)
  // Save/restore for the rigid path's extra cbuffer slots (mirrors the skinned path).
  ID3D11Buffer* prev_world_saved_cb[kRigidPrevWorldSlots] = {};
  uint32_t prev_world_slot = 0u;
  ID3D11Buffer* last_bound_world_cb[kRigidPrevWorldSlots] = {};  // our bound world cbs (for the "is ours" check)

  // ── Phase B bone-topology diagnostics (dlaa_phaseb_debug_logging) ──
  // Reveals how the game owns bone buffers so the snapshot KEY can be tuned:
  //  - diag_bone_keys[bone] = set of snapshot keys using that bone handle. A bone
  //    used by >1 key means buffers are SHARED across instances (a bone-handle key
  //    then collides; only (b0,vb0)-style keys can separate them, and same-mesh
  //    instances still mix).
  //  - diag_key_bones[key] = set of bone handles a key has seen across frames. >1
  //    means the game rotates a RING of buffers (a bone-handle key then goes
  //    ring-period stale; the key must NOT include the handle).
  std::unordered_map<uint64_t, std::unordered_set<uint64_t>> diag_bone_keys;  // bone -> keys (sharing)
  std::unordered_map<uint64_t, std::unordered_set<uint64_t>> diag_key_bones;  // key -> bones (ring)
  std::unordered_map<uint64_t, uint64_t> diag_robot_last_frame;  // (vh<<32|ph) -> last robot-diag log frame
  // Per-VS bind summary: vs-hash -> {real prev-bone snapshot binds, identity
  // placeholder binds}. Tells us which patched VSs actually re-skin with the
  // PREVIOUS frame's bones and which fall back to the identity placeholder
  // (garbage prevNDC -> E=0). Logged+cleared by LogBoneTopology.
  std::unordered_map<uint32_t, std::array<uint64_t, 2>> diag_bind_counts;
  uint64_t diag_topology_log_frame = 0u;  // frame of the last topology summary log

  // ── Phase 0 prev-pose probe state (separate DLAAPhase0Logging toggle) ──
  // Last vertex-stage t0 SRV push = the game's bone StructuredBuffer. The draw
  // hook correlates it with the current per-object VS hash to tell skinned vs
  // World-only VSs, detect one buffer shared across characters, and (new) read
  // the bound vertex buffer's BindFlags to tell GPU-skinned (UAV) from
  // CPU-skinned buffers — the Luma-style prev-vertex capture only works if the
  // char vertex buffers are UAV-flagged.
  reshade::api::resource_view last_bone_srv = {};  // bone StructuredBuffer SRV at VS t0
  reshade::api::resource last_bone_res = {};       // its underlying resource
  uint32_t last_bone_size = 0u;                    // buffer byte size
  uint32_t last_bone_stride = 0u;                  // element stride (64 for float4x4)
  // Per per-object VS hash -> bone buffer handle seen (0 = none = World-based).
  // Reveals handle reuse across characters and which VSs are truly skinned.
  std::unordered_map<uint32_t, uint64_t> p0_vs_bone_handle;
  // Per per-object VS hash -> vertex-buffer BindFlags (bitfield). A UAV bit
  // (D3D11_BIND_UNORDERED_ACCESS = 0x40) means the game GPU-skins into this
  // buffer, so a Luma-style prev-vertex capture is feasible for that mesh.
  std::unordered_map<uint32_t, uint32_t> p0_vs_vb_bind_flags;

  // Velocity compute b0 placeholder: the CS layout binds a constant buffer at b0
  // but the shader never reads it (all matrices come from the push constants at
  // b13). When the game's scene CBV was never captured (scene VS not in the
  // hash list, or an untracked pipeline), binding this addon-owned 64-byte
  // buffer keeps the descriptor valid so DLAA can still deploy from the
  // upload-captured ViewProjection.
  reshade::api::resource velocity_dummy_cb = {};
  reshade::api::buffer_range velocity_dummy_cbv = {};
  reshade::api::resource_view captured_depth_srv = {};
  reshade::api::resource captured_depth_res = {};
  // OPT 6: view handles already classified as NOT depth-format (skips repeated
  // get_resource_from_view/get_resource_desc on the same texture at t0/t1).
  std::unordered_set<uint64_t> non_depth_views;
  // OPT 10/12: view handle -> resource handle cache for the t0 color capture and
  // the per-bind RTV0 capture. Views map to one immutable resource; entries are
  // erased on destroy_resource_view so handle reuse cannot go stale.
  std::unordered_map<uint64_t, uint64_t> view_resource_cache;
  uint64_t captured_rtv0_view = 0u;  // OPT 12: view the current captured_rtv0_res was resolved from
  uint32_t depth_source_hash = 0u;  // PS hash that last pushed the captured depth (source identity)
  bool depth_primary_captured = false;  // a perspective (non-linear) depth was captured this frame
  // ── Frame-pairing diagnostic ──
  // The velocity reprojection must pair depth_N with VP_N (and reproject through
  // prevVP = VP_{N-1}). If the captured depth or VP belongs to a different frame
  // (N-1/N-2), the error scales with the per-frame displacement -> invisible at
  // 170 FPS (tiny motion) but glaring at 30 FPS (large motion). Stamps record
  // which frame_index each input was captured on + the resource identity, so we
  // can prove/disprove the N / N-1 pairing directly.
  uint32_t depth_capture_frame = 0u;      // frame_index when captured_depth_res was last set
  uint64_t depth_capture_res_handle = 0u;  // resource handle at depth capture (ping-pong detection)
  uint32_t vp_read_frame = 0u;            // frame_index when ReadSceneMatrices captured curr VP
  uint64_t vp_cbv_handle = 0u;            // _Globals buffer handle the VP was read from
  uint32_t prev_vp_frame = 0u;            // frame_index the current prev_view_proj was captured on
  reshade::api::resource_view captured_color_srv = {};
  reshade::api::resource captured_color_res = {};
  reshade::api::resource captured_rtv0_res = {};

  // Camera matrices for depth-projection velocity (read from the upload capture)
  std::array<float, 16> prev_view_proj = {};
  std::array<float, 16> curr_view_proj = {};
  std::array<float, 16> curr_view_proj_inv = {};
  bool matrices_valid = false;
  float viewport_w = 2560.f, viewport_h = 1440.f;
  float swapchain_w = 2560.f, swapchain_h = 1440.f;
  float jitter_x = 0.f, jitter_y = 0.f;             // RENDER jitter (what the source patch applies)
  float report_jitter_x = 0.f, report_jitter_y = 0.f;  // REPORT jitter (what NGX is told; = render unless decoupled)
  float prev_jitter_x = 0.f, prev_jitter_y = 0.f;  // previous frame's jitter (for MV jitter-delta baking)
  // OPT 8: monotonic per-presented-frame jitter identity. frame_index advances
  // inside RunDLAA (and never in AA=Off/FXAA), so it cannot identify "this
  // frame's jitter"; this epoch is bumped once per present by UpdateJitter.
  uint32_t jitter_epoch = 0u;
  // Global jitter (Jitter Method = Global): unjittered ViewProjection captured
  // from the game's b0 _Globals upload, plus the last VP write state so the
  // per-draw bind-time write only happens when the jitter state actually flips.
  std::array<float, 16> globals_unjittered_vp = {};
  bool globals_vp_captured = false;
  bool globals_last_vp_jittered = false;
  // Per-buffer record of the UNJITTERED VP captured from each _Globals upload.
  // Used by the draw-time effect un-jitter so an effect draw reverts to its OWN
  // buffer's unjittered VP (never a stale one from another buffer).
  struct GlobalsBufferRec {
    reshade::api::resource res = {};
    std::array<float, 16> unjittered_vp = {};
    bool depth_only = false;  // character depth/shadow pass buffer: keep VP UNJITTERED
    uint64_t buffer_size = 0u;  // OPT 4/7: buffer byte size cached at upload time (skips get_resource_desc per draw)
    uint64_t upload_seq = 0u;  // bumped on every captured _Globals upload (and Map/Unmap invalidation)
    // OPT 8: upload_seq / jitter epoch / jitter state at our last draw-time
    // jitter write. A repeat write in the same jitter epoch with the same seq +
    // jitter state is a no-op.
    uint64_t jitter_write_seq = ~0ull;
    uint32_t jitter_write_epoch = 0u;
    bool jitter_write_jittered = false;
  };
  std::vector<GlobalsBufferRec> globals_recs;
  // OPT 7: handle -> index into globals_recs (always maintained on push_back;
  // gives O(1) lookups in FindGlobalsRec instead of a linear scan over up to
  // 128 records). Records are never erased, so indices stay valid.
  std::unordered_map<uint64_t, uint32_t> globals_rec_index;
  // A buffer's description never changes while the resource lives, so the
  // upload/Map hooks cache it per handle instead of calling get_resource_desc.
  // Erased on destroy because handles are reused after it.
  struct BufferDescInfo {
    bool is_buffer = false;
    uint32_t stride = 0u;
    uint64_t size = 0u;
  };
  std::unordered_map<uint64_t, BufferDescInfo> buffer_desc_cache;
  // OPT 5: per-draw VS/PS hashes, cached ONCE per draw by the draw hook and
  // shared across all per-draw helpers when DLAAPhaseBSharedState is on.
  uint32_t draw_vh = 0u, draw_ph = 0u;
  uint32_t globals_patch_count = 0;  // _Globals uploads captured this frame (diag)
  uint32_t globals_map_count = 0;    // large buffers mapped this frame (diag)
  reshade::api::resource last_b0_buffer = {};  // last b0 CB bound (global jitter writes VP here at draw time)
  bool in_own_upload = false;  // recursion guard: we're re-issuing a jittered _Globals upload
  ID3D11DeviceContext* native_immediate_ctx = nullptr;  // for re-issued uploads; released in Destroy
  uint32_t frame_index = 0u;
  uint32_t evals_this_frame = 0u;  // EvaluateDLSS calls this frame (diag: must be 1 per presented frame)
  // DLSS history pairing: RunDLAA skips presents that do not deploy, so evals
  // are paired against a per-present index (frame_index also advances in RunDLAA).
  uint64_t present_index = 0u;
  uint64_t last_eval_present = UINT64_MAX;
  std::chrono::steady_clock::time_point last_present_time{};  // for DLSS InFrameTimeDeltaInMsec
  bool resources_created = false;
  // Crash capture ring buffer: every draw is recorded in memory (bounded); when
  // the GPU dies (velocity pipeline creation fails with DEVICE_REMOVED, or a
  // present fails), the ring is flushed to drawtrace.log. This captures the
  // EXACT draws around the fault — the old 4000-draw file window closed before
  // the async GPU fault surfaced, missing the faulting draw entirely.
  std::deque<std::string> crash_ring;
  bool crash_ring_dumped = false;
  // item.log consecutive-duplicate throttle: only append a line when the
  // (vs,ps,rtvs,motionRTV) signature CHANGES. Identical consecutive item draws
  // are counted and summarized once ("skipped N identical item draws") so
  // item.log stays short enough to parse (was >10k mostly-duplicate lines).
  char item_log_last_sig[160] = {};
  uint32_t item_log_dup_count = 0u;
  // Save/restore of the patched VS's extra t#/b# slots: the patched VS reads an
  // addon structured SRV (prev-bones) + cbuffer (prevVP) at slots that were
  // "free" for the char VSs, but leaving them bound leaks our structured SRV
  // into LATER draws whose VS may read that slot as a Texture2D -> GPU fault
  // (TDR). We save the game's prior bindings here and restore them at the next
  // draw (only if our placeholder is still bound, i.e. the game didn't rebind).
  ID3D11ShaderResourceView* prev_bone_saved_srv[kBoneSlots] = {};
  ID3D11Buffer* prev_vp_saved_cb = nullptr;
  uint32_t prev_bone_slot = 0u;
  uint32_t prev_vp_slot = 0u;
  bool patched_bind_restore_pending = false;

  // ── Hang watchdog (scene-3 loading-screen freeze) ──
  // Only runs after a dump toggle (DLAAPhaseBDump or DLAAPhaseWItemDump) is
  // enabled: a background thread writes a heartbeat to watchdog.log every 250 ms
  // while the render thread keeps `watchdog_progress` stamped at every interesting
  // spot (pipeline patch start/end, draw hook enter/done, present). When the
  // game freezes, the render thread stops advancing the string, so the LAST
  // repeated heartbeat names the exact spot — splitting the two failure modes
  // we keep going back and forth on:
  //   * stuck after "create_pipeline phaseE patched PS 0x..->0x.."
  //       => blocked inside the driver's CreatePixelShader => driver COMPILE
  //          hang on that patched shader pair (no CPU assertion can catch it)
  //   * stuck after "draw done vs=0x.. ps=0x.."
  //       => blocked inside the driver's Draw/DrawIndexed => GPU EXECUTION
  //          hang on that patched draw
  std::mutex watchdog_mutex;
  char watchdog_progress[512] = "init";  // FIXED buffer: zero heap allocation inside the
                                         // lock scope, so a hung/corrupt heap can never
                                         // deadlock the watchdog against the render thread
  std::atomic<bool> watchdog_running{false};
  std::atomic<uint64_t> watchdog_ping{0};  // bumped every heartbeat; proves the watchdog
                                           // thread is alive even when the progress stalls
  std::thread watchdog_thread;

  reshade::api::sampler point_sampler = {};

  // Previous-frame color scratch (reprojection debug mode)
  reshade::api::resource prev_color_texture = {};
  reshade::api::resource_view prev_color_srv = {};
  // A+C: previous-frame depth (R24G8_TYPELESS + R24_UNORM_X8 SRV) for the depth
  // reprojection consistency check. Created natively; released in Destroy().
  ID3D11Texture2D* prev_depth_tex = nullptr;
  reshade::api::resource_view prev_depth_srv = {};   // .handle = native R24_UNORM_X8 SRV
  bool prev_depth_valid = false;                     // true once a frame has been captured

  // Native MV-debug resources (bypass ReShade pipeline creation; display via NGX output)
  ID3D11ComputeShader* dbg_cs = nullptr;
  ID3D11UnorderedAccessView* dbg_out_uav = nullptr;
  DXGI_FORMAT dbg_out_uav_fmt = DXGI_FORMAT_UNKNOWN;  // ngx format the UAV was created for
  ID3D11ShaderResourceView* dbg_vel_srv = nullptr;
  ID3D11ShaderResourceView* dbg_color_srv = nullptr;
  ID3D11ShaderResourceView* dbg_prev_srv = nullptr;
  ID3D11SamplerState* dbg_linear_sampler = nullptr;
  ID3D11Buffer* dbg_cb = nullptr;

  ID3D11Texture2D* ngx_dump_staging = nullptr;   // CPU-readable copy of NGX output (luma diag)
  bool hdr_detected = false;                     // _renodx-senkiseki.addon64 loaded (Phase 3 auto-default)
  bool dlaa_ran_this_frame = false;              // DLSS bound t0 at a final_blending draw this frame
  bool dlaa_ran_at_dof_producer = false;         // DLSS evaluated at the DOF producer this frame
  bool dof_scene_written_after_dlaa = false;     // the scene RT was bound again after that eval
  uint32_t dof_scene_reads_this_frame = 0u;      // qualifying post-scene reads seen so far this frame
  uint32_t dof_reads_before_last_scene_write = 0u;  // read counter at the last draw that wrote the scene
  uint32_t dof_reads_to_skip = 0u;               // skip count learned at present from the previous frame
  // Pre-ToneMap DOF resolve: the final's t0 (raw scene) and t3 (FocusBuffer,
  // full-res non-depth) resources, captured at the final. The first post-scene
  // draw that reads t0 without a depth-stencil runs the DLSS eval, so the DOF
  // chain consumes the resolved scene instead of the aliased one.
  reshade::api::resource dof_scene_res = {};
  reshade::api::resource dof_focus_res = {};
  // DOF depth stabilization: temporally filtered depth bound to the final's t1
  // so the DOF sharp/blur lerp does not flip with the DLAA jitter.
  ID3D11ComputeShader* dof_depth_cs = nullptr;
  ID3D11Texture2D* dof_depth_tex[2] = {};
  ID3D11ShaderResourceView* dof_depth_srv[2] = {};
  ID3D11UnorderedAccessView* dof_depth_uav[2] = {};
  ID3D11ShaderResourceView* dof_velocity_srv = nullptr;
  ID3D11SamplerState* dof_depth_sampler = nullptr;
  ID3D11Buffer* dof_depth_cb = nullptr;
  uint32_t dof_depth_write_index = 0u;
  uint32_t dof_depth_w = 0u;
  uint32_t dof_depth_h = 0u;
  bool dof_depth_history_valid = false;
  bool dof_depth_ready_this_frame = false;
  // Scene alpha restore: DLSS does not resolve alpha, and the bloom chain uses
  // the scene alpha as its glow mask, so the resolved RGB is recomposited with
  // the game alpha before any consumer reads the NGX output.
  ID3D11ComputeShader* alpha_restore_cs = nullptr;
  ID3D11Texture2D* alpha_restore_tex = nullptr;
  ID3D11UnorderedAccessView* alpha_restore_uav = nullptr;
  ID3D11Buffer* alpha_restore_cb = nullptr;
  uint32_t alpha_restore_w = 0u;
  uint32_t alpha_restore_h = 0u;
  DXGI_FORMAT alpha_restore_format = DXGI_FORMAT_UNKNOWN;
  DlaaDeployDiag dlaa_diag;                      // deployment reason/status diagnostics
  std::optional<renodx::utils::dlss::debug::TaggedResourceProviderHandle> tagged_provider;

  // ── Robust DLSS color source (Phase 3 fix) ──
  // The game's PS t0 at the FXAA draw IS the composite. Read it live so the
  // DLSS input is immune to the event capture's failure modes under the HDR mod
  // (hash-0 "Pipeline not found" skip, or our own NGX-output t0 bind re-firing
  // the capture hook). Native AddRef'd pointers.
  ID3D11ShaderResourceView* live_color_srv = nullptr;
  ID3D11Resource* live_color_res = nullptr;
  uint32_t color_capture_frame = 0u;             // last successful event color capture
  ID3D11Texture2D* color_dump_staging = nullptr; // CPU readback for the color-source diag
  // Motion-buffer content readback (per-object velocity diagnostic): a center
  // crop of the motion target is copied to staging at present and
  // mapped one throttle tick later, so the log shows what the velocity compute
  // actually decodes at character pixels.
  ID3D11Texture2D* motion_dump_staging = nullptr;
  uint32_t motion_dump_last_issue = 0u;
  bool motion_dump_pending = false;
  ID3D11Texture2D* vel_dump_staging = nullptr;  // velocity-buffer readback (mode 7): shows exactly what the HSV view displays
  // Frame-burst per-object delta dump (DLAAPhaseBVelFrameDump): a full-res
  // staging for the per-frame decode + how many frames are left in the burst.
  ID3D11Texture2D* motion_burst_staging = nullptr;
  uint32_t motion_burst_remaining = 0u;
  bool char_debug_prev_on = false;          // last-frame DLAAPhaseBCharMotionDebug state (rising-edge detect)
  bool motion_burst_auto_armed = false;     // char-debug master toggle armed one automatic velocity burst
  uint64_t diag_ctx_until = 0u;             // frame-burst context capture: log per-draw Phase B diag
                                            // unthrottled through this frame (armed by a maxD spike)
};

// ── Deployment diagnostics helpers ──
static void DlaaDiagSet(DeviceData* d, uint32_t reason, const char* fmt, ...) {
  if (!d) return;
  d->dlaa_diag.reason = reason;
  va_list args;
  va_start(args, fmt);
  vsnprintf(d->dlaa_diag.detail, sizeof(d->dlaa_diag.detail), fmt, args);
  va_end(args);
}
static void DlaaDiagOk(DeviceData* d) {
  if (!d) return;
  d->dlaa_diag.reason = kDlaaReasonOk;
  d->dlaa_diag.detail[0] = '\0';
}
// Last D3D11 DeviceData, for the ImGui status row (render thread only).
static DeviceData* g_dlaa_diag_device = nullptr;

// 1 Hz deployment status line: every gate input + the last-seen capture
// candidates, so a single log line names why DLAA is not deploying.
static void DlaaDeployStatusLog(reshade::api::device* dev, DeviceData* d) {
  if (!dev || !d) return;
  auto& diag = d->dlaa_diag;
  auto res_info = [&](reshade::api::resource res, char* out, size_t out_size) {
    int fmt = 0;
    uint32_t w = 0u, h = 0u;
    if (res.handle) {
      auto rd = dev->get_resource_desc(res);
      if (rd.type == reshade::api::resource_type::texture_2d) {
        fmt = (int)rd.texture.format;
        w = rd.texture.width;
        h = rd.texture.height;
      }
    }
    snprintf(out, out_size, "0x%llX %ux%u fmt=%d", (unsigned long long)res.handle, w, h, fmt);
  };
  char color[80], depth[80], rtv0[80];
  res_info(d->captured_color_res, color, sizeof(color));
  res_info(d->captured_depth_res, depth, sizeof(depth));
  res_info(d->captured_rtv0_res, rtv0, sizeof(rtv0));
  const bool hdr_path = (int)shader_injection.dlaa_hdr_inject == 1 ||
                        ((int)shader_injection.dlaa_hdr_inject == 0 && d->hdr_detected);
  char buf[768];
  snprintf(buf, sizeof(buf),
           "[DLAA] status: aa=%d hdr=%d path=%s entry(final=%u dof=%u fxaa=%u) run=%u ok=%u lastEntry=%s | "
           "reason=%s detail=%s | color=%s f=%u | depth=%s f=%u | rtv0=%s f=%u | "
           "globalsVP=%d matrices=%d | lastT0=0x%08X lastB0Vs=0x%08X tracked=%d b0buf=0x%llX | "
           "depthCand=%d %ux%u b=%u reject=%s | ngx=sup%d init%d feat%d evalFail%d | "
           "velpipe=%d prevDepth=%d dlssOut=%s invalidations=%u",
           (int)shader_injection.dlaa_enabled, (int)d->hdr_detected, hdr_path ? "pre" : "composite",
           diag.final_entry, diag.dof_entry, diag.fxaa_entry, diag.run_calls, diag.eval_ok,
           diag.last_deploy_entry == 1u ? "final" : diag.last_deploy_entry == 2u ? "fxaa"
               : diag.last_deploy_entry == 3u ? "dof" : "none",
           DlaaReasonName(diag.reason), diag.detail,
           color, d->color_capture_frame, depth, d->depth_capture_frame, rtv0, diag.rtv0_capture_frame,
           (int)d->globals_vp_captured, (int)d->matrices_valid,
           diag.last_t0_ps_hash, diag.last_b0_vs_hash, (int)diag.last_b0_vs_tracked,
           (unsigned long long)d->last_b0_buffer.handle,
           diag.last_depth_fmt, diag.last_depth_w, diag.last_depth_h, diag.last_depth_binding,
           DlaaDepthRejectName(diag.last_depth_reject),
           (int)senkiseki3::dlss::ngx.supported, (int)senkiseki3::dlss::ngx.initialized,
           (int)(senkiseki3::dlss::ngx.feature != nullptr), (int)senkiseki3::dlss::ngx.eval_failed,
           (int)(d->velocity_pipeline.handle != 0u), (int)(d->prev_depth_srv.handle != 0u),
           (senkiseki3::dlss::dlss_output_format == DXGI_FORMAT_R16G16B16A16_FLOAT) ? "float" : "8bit",
           diag.capture_invalidations);
  MotionReportLog(reshade::log::level::info, buf);
}

// Live ImGui row (same content as the status line) for the settings panel.
static bool DlaaStatusDraw() {
  auto* d = g_dlaa_diag_device;
  if (!d) {
    ImGui::Text("DLAA: no D3D11 device");
    return false;
  }
  const auto& diag = d->dlaa_diag;
  ImGui::Text("Deploy: %s", diag.deploy_active ? "ON" : "OFF");
  ImGui::Text("Reason: %s", DlaaReasonName(diag.reason));
  if (diag.detail[0] != '\0') ImGui::TextWrapped("%s", diag.detail);
  ImGui::Text("Entry: final=%u dof=%u fxaa=%u run=%u ok=%u fail=%u noEntry=%u",
              diag.final_entry_last, diag.dof_entry_last, diag.fxaa_entry_last, diag.run_calls_last,
              diag.eval_ok_last, diag.eval_fail_last, diag.presents_without_entry);
  ImGui::Text("DOF: ps=0x%08X sceneSlot=%u skip=%u", diag.last_dof_ps, diag.last_dof_slot, d->dof_reads_to_skip);
  ImGui::Text("Bone root: cpu=%u gpu=%u", diag.bone_root_cpu_last, diag.bone_root_gpu_last);
  ImGui::Text("Color f=%u  Depth f=%u  RTV0 f=%u  b0buf=0x%llX",
              d->color_capture_frame, d->depth_capture_frame, diag.rtv0_capture_frame,
              (unsigned long long)d->last_b0_buffer.handle);
  ImGui::Text("LastT0=0x%08X  LastB0Vs=0x%08X tracked=%d",
              diag.last_t0_ps_hash, diag.last_b0_vs_hash, (int)diag.last_b0_vs_tracked);
  ImGui::Text("DepthCand fmt=%d %ux%u b=%u reject=%s", diag.last_depth_fmt,
              diag.last_depth_w, diag.last_depth_h, diag.last_depth_binding,
              DlaaDepthRejectName(diag.last_depth_reject));
  ImGui::Text("NGX sup=%d init=%d feat=%d evalFail=%d",
              (int)senkiseki3::dlss::ngx.supported, (int)senkiseki3::dlss::ngx.initialized,
              (int)(senkiseki3::dlss::ngx.feature != nullptr), (int)senkiseki3::dlss::ngx.eval_failed);
  ImGui::Text("globalsVP=%d matrices=%d HDR=%d path=%s dlssOut=%s",
              (int)d->globals_vp_captured, (int)d->matrices_valid,
              (int)d->hdr_detected,
              ((int)shader_injection.dlaa_hdr_inject == 1 ||
               ((int)shader_injection.dlaa_hdr_inject == 0 && d->hdr_detected))
                  ? "pre" : "composite",
              (senkiseki3::dlss::dlss_output_format == DXGI_FORMAT_R16G16B16A16_FLOAT) ? "float" : "8bit");
  return false;
}

// OPT 5: per-draw shader hashes. When DLAAPhaseBSharedState is on, the draw
// hook queries GetCurrentState ONCE per draw and caches the VS/PS hashes in
// DeviceData; every per-draw helper reads them through these accessors instead
// of issuing its own GetCurrentState (a data-store lookup). When the toggle is
// off they behave exactly as before (each caller queries state itself). NOTE:
// only DRAW-hook helpers use these — push/event hooks query state directly
// because their state can differ from the last draw.
static uint32_t CurrentVsHash(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (g_opt_shared_state >= 0.5f && d) return d->draw_vh;
  return renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::vertex_shader);
}
static uint32_t CurrentPsHash(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (g_opt_shared_state >= 0.5f && d) return d->draw_ph;
  return renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::pixel_shader);
}

// ── Hang watchdog (full definitions live below WritePhasebDump; forward
// declarations so the draw hooks + pipeline patcher + present can stamp the
// current spot).
static void WatchdogSet(DeviceData* d, const char* fmt, ...);
static void WatchdogStampDraw(reshade::api::command_list* cmd_list, DeviceData* d, const char* tag);
static void WatchdogStart(DeviceData* d);
static void WatchdogStop(DeviceData* d);

// DLSS dispatch (defined below): color_slot selects which PS t0..N the game's
// color source is read from and where the DLAA output is bound.
static bool RunDLAA(reshade::api::command_list* cmd_list, uint32_t color_slot);

// ── Halton jitter ──
constexpr uint32_t kJitterPhaseCount = 8u;
static float Halton(uint32_t n, uint32_t base) {
  float r = 0.f, inv = 1.f / (float)base, f = 1.f;
  while (n) { f *= inv; r += f * (float)(n % base); n /= base; }
  return r;
}

// ── Destroy ──
static void Destroy(reshade::api::device* dev, DeviceData* d) {
  if (!dev || !d) return;
  WatchdogStop(d);  // join the heartbeat thread before tearing down DeviceData
  auto dr = [&](reshade::api::resource& r) { if(r.handle) dev->destroy_resource(r); r={}; };
  auto dv = [&](reshade::api::resource_view& v) { if(v.handle) dev->destroy_resource_view(v); v={}; };
  auto dp = [&](reshade::api::pipeline& p) { if(p.handle) dev->destroy_pipeline(p); p={}; };
  auto dl = [&](reshade::api::pipeline_layout& l) { if(l.handle) dev->destroy_pipeline_layout(l); l={}; };

  if (d->tagged_provider) {
    (void)renodx::utils::dlss::debug::PublishTaggedResources(*d->tagged_provider, {});
  }
  dv(d->velocity_srv); dv(d->velocity_uav); dr(d->velocity_texture);
  dp(d->velocity_pipeline); dl(d->velocity_layout); FreeTables(dev, d->velocity_tables);
  dv(d->effect_mask_srv); dv(d->effect_mask_rtv); dr(d->effect_mask_texture);
  dv(d->motion_srv); dv(d->motion_rtv); dr(d->motion_texture);
  d->motion_rtv_appended = false;
  if (d->phasee_active_original_ps) {
    d->phasee_active_original_ps->Release();
    d->phasee_active_original_ps = nullptr;
  }
  d->phasee_active_patched_ps = nullptr;
  d->phasee_active_ps_hash = 0u;
  for (auto& [hash, info] : d->phasee_ps_candidates) {
    (void)hash;
    if (info.native_patched) info.native_patched->Release();
  }
  d->phasee_ps_candidates.clear();
  d->last_rtv_count = 0; d->last_dsv = {};
  d->view_resource_cache.clear();
  d->buffer_desc_cache.clear();
  d->captured_rtv0_view = 0u;
  d->phasee_twin_binding_intact = false;
  dv(d->captured_depth_srv); dv(d->captured_color_srv);
  d->captured_depth_res = {}; d->captured_color_res = {};
  d->dof_scene_res = {}; d->dof_focus_res = {};
  d->matrices_valid = false;
  if (d->point_sampler.handle) dev->destroy_sampler(d->point_sampler);
  d->point_sampler = {};
  if (d->velocity_dummy_cb.handle) dev->destroy_resource(d->velocity_dummy_cb);
  d->velocity_dummy_cb = {};
  d->velocity_dummy_cbv = {};
  dv(d->prev_color_srv); dr(d->prev_color_texture);
  if (d->prev_depth_srv.handle) { reinterpret_cast<ID3D11ShaderResourceView*>(d->prev_depth_srv.handle)->Release(); d->prev_depth_srv = {}; }
  if (d->prev_depth_tex) { d->prev_depth_tex->Release(); d->prev_depth_tex = nullptr; }
  d->prev_depth_valid = false;
  if (d->native_immediate_ctx) { d->native_immediate_ctx->Release(); d->native_immediate_ctx = nullptr; }
  if (d->dbg_cs) { d->dbg_cs->Release(); d->dbg_cs = nullptr; }
  if (d->dbg_out_uav) { d->dbg_out_uav->Release(); d->dbg_out_uav = nullptr; }
  if (d->dbg_vel_srv) { d->dbg_vel_srv->Release(); d->dbg_vel_srv = nullptr; }
  if (d->dbg_color_srv) { d->dbg_color_srv->Release(); d->dbg_color_srv = nullptr; }
  if (d->dbg_prev_srv) { d->dbg_prev_srv->Release(); d->dbg_prev_srv = nullptr; }
  if (d->dbg_linear_sampler) { d->dbg_linear_sampler->Release(); d->dbg_linear_sampler = nullptr; }
  if (d->dbg_cb) { d->dbg_cb->Release(); d->dbg_cb = nullptr; }
  if (d->dof_depth_cs) { d->dof_depth_cs->Release(); d->dof_depth_cs = nullptr; }
  if (d->dof_velocity_srv) { d->dof_velocity_srv->Release(); d->dof_velocity_srv = nullptr; }
  for (uint32_t i = 0u; i < 2u; ++i) {
    if (d->dof_depth_uav[i]) { d->dof_depth_uav[i]->Release(); d->dof_depth_uav[i] = nullptr; }
    if (d->dof_depth_srv[i]) { d->dof_depth_srv[i]->Release(); d->dof_depth_srv[i] = nullptr; }
    if (d->dof_depth_tex[i]) { d->dof_depth_tex[i]->Release(); d->dof_depth_tex[i] = nullptr; }
  }
  if (d->dof_depth_sampler) { d->dof_depth_sampler->Release(); d->dof_depth_sampler = nullptr; }
  if (d->dof_depth_cb) { d->dof_depth_cb->Release(); d->dof_depth_cb = nullptr; }
  d->dof_depth_write_index = 0u;
  d->dof_depth_w = 0u;
  d->dof_depth_h = 0u;
  d->dof_depth_history_valid = false;
  d->dof_depth_ready_this_frame = false;
  if (d->alpha_restore_cs) { d->alpha_restore_cs->Release(); d->alpha_restore_cs = nullptr; }
  if (d->alpha_restore_uav) { d->alpha_restore_uav->Release(); d->alpha_restore_uav = nullptr; }
  if (d->alpha_restore_tex) { d->alpha_restore_tex->Release(); d->alpha_restore_tex = nullptr; }
  if (d->alpha_restore_cb) { d->alpha_restore_cb->Release(); d->alpha_restore_cb = nullptr; }
  d->alpha_restore_w = 0u;
  d->alpha_restore_h = 0u;
  d->alpha_restore_format = DXGI_FORMAT_UNKNOWN;
  d->dof_scene_written_after_dlaa = false;
  d->dof_scene_reads_this_frame = 0u;
  d->dof_reads_before_last_scene_write = 0u;
  d->dof_reads_to_skip = 0u;
  if (d->ngx_dump_staging) { d->ngx_dump_staging->Release(); d->ngx_dump_staging = nullptr; }
  if (d->color_dump_staging) { d->color_dump_staging->Release(); d->color_dump_staging = nullptr; }
  if (d->motion_dump_staging) { d->motion_dump_staging->Release(); d->motion_dump_staging = nullptr; }
  if (d->vel_dump_staging) { d->vel_dump_staging->Release(); d->vel_dump_staging = nullptr; }
  if (d->motion_burst_staging) { d->motion_burst_staging->Release(); d->motion_burst_staging = nullptr; }
  if (d->live_color_srv) { d->live_color_srv->Release(); d->live_color_srv = nullptr; }
  if (d->live_color_res) { d->live_color_res->Release(); d->live_color_res = nullptr; }
  d->color_capture_frame = 0u;
  if (d->prev_vp_cb) { d->prev_vp_cb->Release(); d->prev_vp_cb = nullptr; }
  if (d->prev_bones_srv) { d->prev_bones_srv->Release(); d->prev_bones_srv = nullptr; }
  if (d->prev_bones_buffer) { d->prev_bones_buffer->Release(); d->prev_bones_buffer = nullptr; }
  for (auto& [key, snap] : d->prev_bone_snaps) {
    (void)key;
    for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
      if (snap.cur_srv[s]) snap.cur_srv[s]->Release();
      if (snap.cur_buffer[s]) snap.cur_buffer[s]->Release();
      if (snap.prev_srv[s]) snap.prev_srv[s]->Release();
      if (snap.prev_buffer[s]) snap.prev_buffer[s]->Release();
    }
  }
  d->prev_bone_snaps.clear();
  d->bone_group_index_dirty = true;
  d->diag_bone_keys.clear();
  d->diag_key_bones.clear();
  d->diag_topology_log_frame = 0u;
  d->bound_real_prev_bones = false;
  for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
    if (d->prev_bone_saved_srv[s]) { d->prev_bone_saved_srv[s]->Release(); d->prev_bone_saved_srv[s] = nullptr; }
    d->last_bound_bone_srv[s] = nullptr;
  }
  if (d->prev_vp_saved_cb) { d->prev_vp_saved_cb->Release(); d->prev_vp_saved_cb = nullptr; }
  d->prev_bone_slot = 0u;
  d->prev_vp_slot = 0u;
  d->patched_bind_restore_pending = false;
  for (auto& [key, snap] : d->prev_world_snaps) {
    (void)key;
    for (auto* cb : snap.cur_buffer)
      if (cb) cb->Release();
    for (auto* cb : snap.prev_buffer)
      if (cb) cb->Release();
  }
  d->prev_world_snaps.clear();
  if (d->prev_world_identity_cb) { d->prev_world_identity_cb->Release(); d->prev_world_identity_cb = nullptr; }
  for (auto& cb : d->prev_world_saved_cb)
    if (cb) { cb->Release(); cb = nullptr; }
  d->prev_world_slot = 0u;
  for (auto& cb : d->last_bound_world_cb) cb = nullptr;
  d->patched_vs_by_hash.clear();
  d->patched_vs_new_hashes.clear();
  d->patched_ps_hashes.clear();
  d->resources_created = false;
}

// ── Create velocity pipeline ──
// ── Velocity pipeline (motion_velocity.cs_5_0) ──
// (FlushCrashRing + MaybeTraceCrashWindow are defined below the draw hooks;
// CreateVelocityPipeline calls FlushCrashRing when the device is found dead.)
static void FlushCrashRing(DeviceData* d);

// Addon-owned b0 placeholder for the velocity compute: the CS layout binds a
// constant buffer at b0 but the shader never reads it (all matrices come from
// the b13 push constants). Keeps the descriptor valid when the game's scene CBV
// was never captured (unlisted/untracked scene VS). Retried at every RunDLAA so
// a transient create failure cannot permanently block deployment.
static bool EnsureVelocityDummyCb(reshade::api::device* dev, DeviceData* d) {
  if (!dev || !d) return false;
  if (d->velocity_dummy_cb.handle) return true;
  // Create through ReShade's API so the descriptor-table emulation tracks it.
  reshade::api::resource_desc rd(64ull, reshade::api::memory_heap::gpu_only,
                                 reshade::api::resource_usage::constant_buffer);
  if (!dev->create_resource(rd, nullptr, reshade::api::resource_usage::constant_buffer,
                            &d->velocity_dummy_cb) || !d->velocity_dummy_cb.handle)
    return false;
  d->velocity_dummy_cbv = {d->velocity_dummy_cb, 0ull, 64ull};
  return true;
}

static bool CreateVelocityPipeline(reshade::api::device* dev, DeviceData* d) {
  if (!dev || !d || d->velocity_pipeline.handle) return true;

  reshade::api::sampler_desc sd = {};
  sd.filter = reshade::api::filter_mode::min_mag_mip_point;
  sd.address_u = sd.address_v = sd.address_w = reshade::api::texture_address_mode::clamp;
  dev->create_sampler(sd, &d->point_sampler);

  // b0 placeholder (unused by the CS): keeps the velocity constant-buffer
  // descriptor non-null when the game's scene CBV was never captured.
  EnsureVelocityDummyCb(dev, d);

  using DS = reshade::api::shader_stage;
  using DT = reshade::api::descriptor_type;
  using DR = reshade::api::descriptor_range;
  using P  = reshade::api::pipeline_layout_param;
  using PT = reshade::api::pipeline_layout_param_type;

  DR sampler_r = {0,0,0,1, DS::all_compute, 1, DT::sampler};
  DR cbv_r     = {0,0,0,1, DS::all_compute, 1, DT::constant_buffer};
  DR srv_r     = {0,0,0,1, DS::all_compute, 1, DT::texture_shader_resource_view};                    // t0 (depth)
  DR motion_r  = {0,1,0,1, DS::all_compute, 1, DT::texture_shader_resource_view};                    // t1 (per-object MV)
  DR mask_r    = {0,2,0,1, DS::all_compute, 1, DT::texture_shader_resource_view};                    // t2 (effect mask)
  DR prev_depth_r = {0,3,0,1, DS::all_compute, 1, DT::texture_shader_resource_view};                 // t3 (prev-frame depth)
  DR uav_r     = {0,0,0,1, DS::all_compute, 1, DT::texture_unordered_access_view};
  reshade::api::constant_range pc_range = {};
  pc_range.binding = 0;
  pc_range.dx_register_index = 13;
  pc_range.count = 60;  // matches motion_velocity.cs_5_0.hlsl cbuffer (15 float4s)
  pc_range.visibility = DS::all_compute;

  P params[8];
  params[0].type = PT::descriptor_table; params[0].descriptor_table = {1, &sampler_r};
  params[1].type = PT::descriptor_table; params[1].descriptor_table = {1, &cbv_r};
  params[2].type = PT::descriptor_table; params[2].descriptor_table = {1, &srv_r};
  params[3].type = PT::descriptor_table; params[3].descriptor_table = {1, &motion_r};
  params[4].type = PT::descriptor_table; params[4].descriptor_table = {1, &uav_r};
  params[5].type = PT::descriptor_table; params[5].descriptor_table = {1, &mask_r};
  params[6].type = PT::descriptor_table; params[6].descriptor_table = {1, &prev_depth_r};
  params[7].type = PT::push_constants;   params[7].push_constants = pc_range;

  if (!dev->create_pipeline_layout(8, params, &d->velocity_layout)) {
    // Unconditional step diagnostics: the dispatch never ran because this (or a
    // later step) fails — the log must say which one.
    LogThrottled("vel-step-layout", reshade::log::level::warning, 3u, 60u,
                 "[DLAA] veloc: create_pipeline_layout FAILED (pc=13,count=48)");
    return false;
  }
  for (uint32_t i = 0; i < 7u; ++i)
    if (!dev->allocate_descriptor_table(d->velocity_layout, i, &d->velocity_tables[i])) {
      LogThrottled("vel-step-table", reshade::log::level::warning, 3u, 60u,
                   "[DLAA] veloc: allocate_descriptor_table %u FAILED", i);
      return false;
    }

  reshade::api::shader_desc cs_desc = {};
  cs_desc.code = __motion_velocity.data();
  cs_desc.code_size = __motion_velocity.size();
  cs_desc.entry_point = "main";
  reshade::api::pipeline_subobject so = {reshade::api::pipeline_subobject_type::compute_shader, 1, &cs_desc};
  const bool pipe_ok = dev->create_pipeline(d->velocity_layout, 1, &so, &d->velocity_pipeline);
  if (!pipe_ok) {
    LogThrottled("vel-step-pipe", reshade::log::level::warning, 3u, 60u,
                 "[DLAA] veloc: create_pipeline(CS) FAILED (code_size=%zu)", __motion_velocity.size());
    // create_pipeline(CS) FAILED means the device was ALREADY removed by an
    // async GPU fault — the ring buffer holds the exact draws around that fault.
    FlushCrashRing(d);
  }
  return pipe_ok;
}

// ── Native MV-debug resources ──
// Robust path: bypasses ReShade pipeline/descriptor-table creation and displays
// through the NGX output texture using the same native SRV bind as the DLAA
// output (which is proven to render on screen).
static bool EnsureDebugNative(reshade::api::device* dev, DeviceData* d) {
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd || !d) return false;

  if (!d->dbg_cs) {
    if (FAILED(nd->CreateComputeShader(__mv_debug.data(), static_cast<SIZE_T>(__mv_debug.size()), nullptr, &d->dbg_cs)))
      return false;
  }
  if (!d->dbg_out_uav || d->dbg_out_uav_fmt != senkiseki3::dlss::ngx.output_format) {
    // Recreate when the NGX output format changes (float-output toggle).
    if (d->dbg_out_uav) { d->dbg_out_uav->Release(); d->dbg_out_uav = nullptr; }
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
    uavd.Format = senkiseki3::dlss::ngx.output_format;
    uavd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    uavd.Texture2D.MipSlice = 0;
    if (FAILED(nd->CreateUnorderedAccessView(senkiseki3::dlss::ngx.output_texture.Get(), &uavd, &d->dbg_out_uav)))
      return false;
    d->dbg_out_uav_fmt = senkiseki3::dlss::ngx.output_format;
  }
  if (!d->dbg_vel_srv) {
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
    D3D11_TEXTURE2D_DESC vtd = {};
    reinterpret_cast<ID3D11Texture2D*>(d->velocity_texture.handle)->GetDesc(&vtd);
    srvd.Format = vtd.Format;  // r16g16_float or r32g32_float (follows the toggle)
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MipLevels = 1;
    if (FAILED(nd->CreateShaderResourceView(reinterpret_cast<ID3D11Resource*>(d->velocity_texture.handle), &srvd, &d->dbg_vel_srv)))
      return false;
  }
  if (!d->dbg_color_srv) {
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
    D3D11_TEXTURE2D_DESC td = {};
    reinterpret_cast<ID3D11Texture2D*>(d->captured_color_res.handle)->GetDesc(&td);
    srvd.Format = td.Format;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MipLevels = 1;
    if (FAILED(nd->CreateShaderResourceView(reinterpret_cast<ID3D11Resource*>(d->captured_color_res.handle), &srvd, &d->dbg_color_srv)))
      return false;
  }
  if (!d->dbg_prev_srv) {
    D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
    srvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvd.Texture2D.MipLevels = 1;
    if (FAILED(nd->CreateShaderResourceView(reinterpret_cast<ID3D11Resource*>(d->prev_color_texture.handle), &srvd, &d->dbg_prev_srv)))
      return false;
  }
  if (!d->dbg_linear_sampler) {
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(nd->CreateSamplerState(&sd, &d->dbg_linear_sampler)))
      return false;
  }
  if (!d->dbg_cb) {
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 16;
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(nd->CreateBuffer(&bd, nullptr, &d->dbg_cb)))
      return false;
  }
  return true;
}

// Ensure the previous-frame color scratch (R8G8B8A8 at viewport size).
static bool EnsurePrevColorTexture(reshade::api::device* dev, DeviceData* d, uint32_t w, uint32_t h) {
  if (!dev || !d || w == 0u || h == 0u) return false;
  if (d->prev_color_texture.handle) {
    auto rd = dev->get_resource_desc(d->prev_color_texture);
    if (rd.texture.width == w && rd.texture.height == h) return true;
    dev->destroy_resource_view(d->prev_color_srv); d->prev_color_srv = {};
    dev->destroy_resource(d->prev_color_texture); d->prev_color_texture = {};
  }
  reshade::api::resource_desc rd = {};
  rd.type = reshade::api::resource_type::texture_2d;
  rd.texture = {w, h, 1, 1, reshade::api::format::r8g8b8a8_unorm, 1};
  rd.heap = reshade::api::memory_heap::gpu_only;
  rd.usage = reshade::api::resource_usage::shader_resource;
  dev->create_resource(rd, nullptr, reshade::api::resource_usage::shader_resource, &d->prev_color_texture);
  reshade::api::resource_view_desc vd(reshade::api::resource_view_type::texture_2d, reshade::api::format::r8g8b8a8_unorm, 0, 1, 0, 1);
  dev->create_resource_view(d->prev_color_texture, reshade::api::resource_usage::shader_resource, vd, &d->prev_color_srv);
  return d->prev_color_texture.handle != 0u && d->prev_color_srv.handle != 0u;
}

// A+C: previous-frame depth for the depth-reprojection consistency check.
// The game's native depth is R24G8 (captured_depth_res), so the copy target
// must use the same typeless format for a legal CopyResource. The SRV reads
// it as R24_UNORM_X8 (0..1), matching g_srcDepth in the velocity compute.
static bool EnsurePrevDepthTexture(reshade::api::device* dev, DeviceData* d, uint32_t w, uint32_t h) {
  if (!dev || !d || w == 0u || h == 0u) return false;
  if (d->prev_depth_tex) {
    D3D11_TEXTURE2D_DESC existing = {};
    d->prev_depth_tex->GetDesc(&existing);
    if (existing.Width == w && existing.Height == h) return true;
    if (d->prev_depth_srv.handle) { reinterpret_cast<ID3D11ShaderResourceView*>(d->prev_depth_srv.handle)->Release(); d->prev_depth_srv = {}; }
    d->prev_depth_tex->Release(); d->prev_depth_tex = nullptr;
    d->prev_depth_valid = false;
  }
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd) return false;
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R24G8_TYPELESS;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(nd->CreateTexture2D(&td, nullptr, &d->prev_depth_tex)) || !d->prev_depth_tex) return false;
  D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
  sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
  sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  sv.Texture2D.MostDetailedMip = 0;
  sv.Texture2D.MipLevels = 1;
  ID3D11ShaderResourceView* srv = nullptr;
  if (FAILED(nd->CreateShaderResourceView(d->prev_depth_tex, &sv, &srv)) || !srv) {
    d->prev_depth_tex->Release(); d->prev_depth_tex = nullptr;
    return false;
  }
  d->prev_depth_srv.handle = reinterpret_cast<uintptr_t>(srv);
  return true;
}

// Keep a CPU-readable copy of the NGX output for the optional luma diagnostic.
static bool EnsureNgxDumpStaging(reshade::api::device* dev, DeviceData* d, uint32_t w, uint32_t h) {
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd || !d || w == 0u || h == 0u) return false;
  // CPU staging for the NGX-output luma diagnostic — match the ngx output
  // format (r8g8b8a8, or r16g16b16a16_float when DLAAHdrFloatOut is on).
  {
    DXGI_FORMAT ngx_fmt = senkiseki3::dlss::ngx.output_format;
    if (ngx_fmt == DXGI_FORMAT_UNKNOWN) ngx_fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (d->ngx_dump_staging) {
      D3D11_TEXTURE2D_DESC td = {};
      d->ngx_dump_staging->GetDesc(&td);
      if (td.Format != ngx_fmt || td.Width != w || td.Height != h) {
        d->ngx_dump_staging->Release(); d->ngx_dump_staging = nullptr;
      }
    }
    if (!d->ngx_dump_staging) {
      D3D11_TEXTURE2D_DESC td = {};
      td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
      td.Format = ngx_fmt;
      td.SampleDesc.Count = 1;
      td.Usage = D3D11_USAGE_STAGING;
      td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(nd->CreateTexture2D(&td, nullptr, &d->ngx_dump_staging))) return false;
    }
  }
  return true;
}

// IEEE 754 half -> float (for the r16g16b16a16_float NGX output luma dump).
static float HalfToFloat(uint16_t h) {
  const uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
  uint32_t exp = (h >> 10) & 0x1Fu;
  uint32_t man = h & 0x3FFu;
  uint32_t f;
  if (exp == 0u) {
    if (man == 0u) {
      f = sign;
    } else {
      exp = 127u - 15u + 1u;
      while ((man & 0x400u) == 0u) { man <<= 1u; --exp; }
      man &= 0x3FFu;
      f = sign | (exp << 23) | (man << 13);
    }
  } else if (exp == 31u) {
    f = sign | 0x7F800000u | (man << 13);
  } else {
    f = sign | ((exp - 15u + 127u) << 23) | (man << 13);
  }
  float out = 0.f;
  std::memcpy(&out, &f, sizeof(out));
  return out;
}

// DIAGNOSTIC: copy the NGX output to a CPU staging texture and log min/avg/max
// RGB luma (throttled ~1 Hz by the caller). Distinguishes "DLSS wrote PURE 0
// (eval/config failure)" from "DLSS wrote DARK-but-nonzero content". Handles
// both r8g8b8a8 and r16g16b16a16_float NGX output. GPU stall acceptable at 1 Hz.
static void LogNgxOutputLuma(ID3D11DeviceContext* cl, DeviceData* d) {
  if (!cl || !d || !d->ngx_dump_staging) return;
  auto* ngx_out = senkiseki3::dlss::ngx.output_texture.Get();
  if (!ngx_out) return;
  cl->CopyResource(d->ngx_dump_staging, ngx_out);
  D3D11_MAPPED_SUBRESOURCE map = {};
  if (FAILED(cl->Map(d->ngx_dump_staging, 0, D3D11_MAP_READ, 0, &map))) return;
  D3D11_TEXTURE2D_DESC td = {};
  d->ngx_dump_staging->GetDesc(&td);
  const bool is_float = (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
  auto* px = static_cast<const uint8_t*>(map.pData);
  double sum = 0.0;
  float mn = 1e9f, mx = -1e9f;
  uint64_t samples = 0;
  const uint32_t stride = map.RowPitch;
  for (uint32_t y = 0; y < td.Height; y += 8) {
    const uint8_t* row = px + (size_t)y * stride;
    for (uint32_t x = 0; x < td.Width; x += 8) {
      float r, g, b;
      if (is_float) {
        const uint16_t* p = reinterpret_cast<const uint16_t*>(row + (size_t)x * 8u);
        r = HalfToFloat(p[0]); g = HalfToFloat(p[1]); b = HalfToFloat(p[2]);
      } else {
        r = row[x * 4 + 0] * (1.f / 255.f);
        g = row[x * 4 + 1] * (1.f / 255.f);
        b = row[x * 4 + 2] * (1.f / 255.f);
      }
      float l = (r + g + b) * (1.f / 3.f);
      sum += l; mn = std::min(mn, l); mx = std::max(mx, l);
      samples++;
    }
  }
  cl->Unmap(d->ngx_dump_staging, 0);
  if (samples == 0) return;
  float avg = (float)(sum / (double)samples);
  char buf[128];
  snprintf(buf, sizeof(buf), "[DLAA] NGX output luma: min=%.3f avg=%.3f max=%.3f (min=0 => DLSS wrote pure black)",
           mn, avg, mx);
  MotionReportLog(reshade::log::level::info, buf);
}

// Ensure the CPU readback staging for the DLSS color-source diagnostic.
static bool EnsureColorDumpStaging(reshade::api::device* dev, DeviceData* d, uint32_t w, uint32_t h) {
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd || !d || w == 0u || h == 0u) return false;
  if (d->color_dump_staging) {
    D3D11_TEXTURE2D_DESC td = {};
    d->color_dump_staging->GetDesc(&td);
    if (td.Width == w && td.Height == h) return true;
    d->color_dump_staging->Release(); d->color_dump_staging = nullptr;
  }
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc.Count = 1;
  td.Usage = D3D11_USAGE_STAGING;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  return SUCCEEDED(nd->CreateTexture2D(&td, nullptr, &d->color_dump_staging));
}

// DIAGNOSTIC: report the ACTUAL color source handed to DLSS — live t0 vs event
// capture, content min/avg/max luma (CPU readback), capture staleness, and the
// FXAA draw's resolved PS hash (0 => "Pipeline not found" capture skip).
static void LogColorSource(reshade::api::command_list* cmd_list, DeviceData* d,
                           ID3D11Resource* color_res, bool using_live) {
  auto* dev = cmd_list->get_device();
  auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!dev || !d || !cl || !color_res) return;

  D3D11_TEXTURE2D_DESC td = {};
  static_cast<ID3D11Texture2D*>(color_res)->GetDesc(&td);

  float mn = 0.f, avg = 0.f, mx = 0.f;
  bool have_luma = false;
  if (td.Format == DXGI_FORMAT_R8G8B8A8_UNORM && EnsureColorDumpStaging(dev, d, td.Width, td.Height)) {
    cl->CopyResource(d->color_dump_staging, color_res);
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (SUCCEEDED(cl->Map(d->color_dump_staging, 0, D3D11_MAP_READ, 0, &map))) {
      auto* px = static_cast<const uint8_t*>(map.pData);
      double sum = 0.0; float mnv = 1e9f, mxv = -1e9f; uint64_t n = 0;
      for (uint32_t y = 0; y < td.Height; y += 8) {
        const uint8_t* row = px + (size_t)y * map.RowPitch;
        for (uint32_t x = 0; x < td.Width; x += 8) {
          float l = (row[x * 4 + 0] + row[x * 4 + 1] + row[x * 4 + 2]) * (1.f / (3.f * 255.f));
          sum += l; mnv = std::min(mnv, l); mxv = std::max(mxv, l); n++;
        }
      }
      cl->Unmap(d->color_dump_staging, 0);
      if (n) { mn = mnv; mx = mxv; avg = (float)(sum / (double)n); have_luma = true; }
    }
  }

  auto* ss = renodx::utils::shader::GetCurrentState(cmd_list);
  uint32_t hash = ss ? renodx::utils::shader::GetCurrentPixelShaderHash(ss) : 0u;
  uint32_t stale = d->frame_index >= d->color_capture_frame ? d->frame_index - d->color_capture_frame : 0u;
  char buf[200];
  if (have_luma) {
    snprintf(buf, sizeof(buf),
      "[DLAA] color src: %s res=0x%llX fmt=%d %ux%u luma=(%.3f,%.3f,%.3f) capStale=%u fxaaHash=0x%X",
      using_live ? "LIVE" : "CAPTURE", (unsigned long long)color_res,
      (int)td.Format, (unsigned)td.Width, (unsigned)td.Height, mn, avg, mx, stale, hash);
  } else {
    snprintf(buf, sizeof(buf),
      "[DLAA] color src: %s res=0x%llX fmt=%d %ux%u (luma readback skipped) capStale=%u fxaaHash=0x%X",
      using_live ? "LIVE" : "CAPTURE", (unsigned long long)color_res,
      (int)td.Format, (unsigned)td.Width, (unsigned)td.Height, stale, hash);
  }
  MotionReportLog(reshade::log::level::info, buf);
}

// ── Effect/particle exclusion mask ──
// Effect passes (particle, transparent, water, etc.) write 1.0 into a full-res
// mask via an appended render target. The velocity compute reads it and writes
// an OFF-SCREEN motion vector there, so DLSS falls back to the current input
// frame (no temporal history) — kills shimmer/ghosting on content DLSS can't
// resolve (particles, transparency).
static const std::array<uint32_t, 3> EFFECT_PS_HASHES = {
    0xD589DF82u,  // particle (0x7D3553A7)
    0x720FE34Cu,  // water/particle (0x8AFF0B4F)
    0xC1BF7F2Eu,  // effect (0x795F3AD3)
    // NOTE: transparent textures (0x728F5ED1 / VS 0xC8FE8FC4) are deliberately
    // NOT excluded. They are static world content that shares the camera's
    // motion with the background, so the velocity compute gives them correct
    // camera MVs and DLAA resolves them cleanly. Excluding them made the masked
    // region show the RAW JITTERED background (single sample, no temporal
    // accumulation) -> everything behind the texture shook/jittered.
};

static bool IsEffectPs(uint32_t hash) {
  for (uint32_t h : EFFECT_PS_HASHES) if (h == hash) return true;
  return false;
}

// Character depth/shadow-casting VSs (skinned, output only SV_POSITION; write
// the character's depth into the MAIN depth buffer). These read
// scene.ViewProjection (c10) which the global source patch jitters — but their
// shadow consumer compares against an UNJITTERED projection, so a jittered
// depth pass makes the character shadow move/shake (8px under the jitter test).
// Per-VS mode leaves them unjittered and shadows are stable, so in global mode
// we mark their buffers and keep them UNJITTERED (skip the source patch).
static DeviceData::GlobalsBufferRec* FindGlobalsRec(DeviceData* d, reshade::api::resource res);  // defined below
static const std::array<uint32_t, 7> DEPTH_VS_HASHES = {
    0xAA8821ECu,  // character shadow (user-reported)
    0xAB857156u,  // hat shadow (draw 1) — was missing, shadow shook in global jitter
    0x78F969DDu,  // character depth
    0xA1D82AA3u,  // character depth
    0x600D64CCu,  // character depth
    0x35FA915Bu,  // shadow
    0x384F1393u,  // shadow
};

static bool IsDepthVs(uint32_t hash) {
  for (uint32_t h : DEPTH_VS_HASHES) if (h == hash) return true;
  return false;
}

// Mark the current b0 _Globals buffer as a character-depth-pass buffer (VP must
// stay UNJITTERED). Called at draw time when the bound VS is a depth VS.
static void MarkDepthBuffer(DeviceData* d, reshade::api::resource res) {
  if (!d || !res.handle) return;
  auto* rec = FindGlobalsRec(d, res);
  if (!rec) {
    if (d->globals_recs.size() < 128) {
      d->globals_recs.push_back({});
      d->globals_recs.back().res = res;
      d->globals_recs.back().depth_only = true;
      d->globals_rec_index[res.handle] = (uint32_t)(d->globals_recs.size() - 1u);
    }
    return;
  }
  rec->depth_only = true;
}

// Create the full-res effect mask (r16g16_float, RT + SRV).
static bool EnsureEffectMask(reshade::api::device* dev, DeviceData* d, uint32_t w, uint32_t h) {
  if (d->effect_mask_texture.handle) return true;
  if (!dev || !d) return false;
  reshade::api::resource_desc rd = {};
  rd.type = reshade::api::resource_type::texture_2d;
  rd.texture = {w, h, 1, 1, reshade::api::format::r16g16_float, 1};
  rd.heap = reshade::api::memory_heap::gpu_only;
  rd.usage = reshade::api::resource_usage::render_target | reshade::api::resource_usage::shader_resource;
  if (!dev->create_resource(rd, nullptr, reshade::api::resource_usage::render_target, &d->effect_mask_texture)) return false;
  reshade::api::resource_view_desc rv(reshade::api::resource_view_type::texture_2d, reshade::api::format::r16g16_float, 0, 1, 0, 1);
  dev->create_resource_view(d->effect_mask_texture, reshade::api::resource_usage::render_target, rv, &d->effect_mask_rtv);
  dev->create_resource_view(d->effect_mask_texture, reshade::api::resource_usage::shader_resource, rv, &d->effect_mask_srv);
  return d->effect_mask_rtv.handle && d->effect_mask_srv.handle;
}

// Append the effect-mask RT to effect passes (called right before their draw).
// The effect PS writes the mask to SV_TARGET1, so the mask RT is inserted at
// RTV index 1 and the pass's own RT1..N shift down one slot.
static void MaybeAppendEffectMask(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (shader_injection.dlaa_exclude_effects < 0.5f) return;
  if (!cmd_list || !d || !d->effect_mask_rtv.handle) return;
  uint32_t phash = CurrentPsHash(cmd_list, d);
  if (!IsEffectPs(phash)) return;
  auto* dev = cmd_list->get_device();
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!dev || !ctx) return;

  // ── Read the REAL output-merger state from the native context ──
  // The effect pass's actual render targets are queried LIVE via
  // OMGetRenderTargets, NOT from d->last_rtvs (the event-tracked set can be
  // stale/mismatched under the HDR mod, which made the append bind a wrong RT0:
  // the effect color o0 rendered off-scene and the effects vanished while the
  // mask o1 still landed in the mask RT).
  ID3D11RenderTargetView* om_rtvs[8] = {};
  ID3D11DepthStencilView* om_dsv = nullptr;
  ctx->OMGetRenderTargets(8, om_rtvs, &om_dsv);
  UINT om_num = 0;
  for (UINT i = 0; i < 8u; ++i) if (om_rtvs[i]) om_num = i + 1u;
  auto release_om = [&]() {
    for (UINT i = 0; i < 8u; ++i) if (om_rtvs[i]) om_rtvs[i]->Release();
    if (om_dsv) om_dsv->Release();
  };
  if (om_num == 0u || om_rtvs[0] == nullptr) { release_om(); return; }

  // D3D11 requires all bound RTs to share identical dimensions — only append
  // the mask to full-res passes. Low-res passes (e.g. particles rendered into
  // a 341x341 buffer) are skipped rather than breaking the draw.
  D3D11_TEXTURE2D_DESC r0_td = {};
  {
    ID3D11Resource* res = nullptr;
    om_rtvs[0]->GetResource(&res);
    if (res) {
      D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      res->GetType(&dim);
      if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
        static_cast<ID3D11Texture2D*>(res)->GetDesc(&r0_td);
      res->Release();
    }
  }
  D3D11_TEXTURE2D_DESC mtd = {};
  reinterpret_cast<ID3D11Texture2D*>(d->effect_mask_texture.handle)->GetDesc(&mtd);
  if (r0_td.Width == 0u || r0_td.Width != mtd.Width || r0_td.Height != mtd.Height) {
    release_om(); return;
  }

  // Clear once per frame before the first effect pass.
  if (!d->effect_mask_cleared_this_frame) {
    const float black[4] = {0.f, 0.f, 0.f, 0.f};
    cmd_list->clear_render_target_view(d->effect_mask_rtv, black);
    d->effect_mask_cleared_this_frame = true;
  }

  // DIAG: real OM state at the effect draw — if exclusion is still broken the
  // log names the exact RT set the effect renders into.
  if (shader_injection.dlaa_debug_logging > 0.5f) {
    char line[256];
    int pos = snprintf(line, sizeof(line), "[DLAA] mask OM: ps=0x%08X rtvs=%u", phash, om_num);
    for (UINT i = 0; i < 8u && i < om_num && pos > 0 && pos < (int)sizeof(line); ++i) {
      if (!om_rtvs[i]) continue;
      D3D11_RENDER_TARGET_VIEW_DESC rtd = {};
      om_rtvs[i]->GetDesc(&rtd);
      ID3D11Resource* r = nullptr;
      om_rtvs[i]->GetResource(&r);
      UINT w = 0, h = 0;
      if (r) {
        D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        r->GetType(&dim);
        if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
          D3D11_TEXTURE2D_DESC t = {};
          static_cast<ID3D11Texture2D*>(r)->GetDesc(&t);
          w = t.Width; h = t.Height;
        }
        r->Release();
      }
      pos += snprintf(line + pos, sizeof(line) - (size_t)pos, " r%d=fmt%d %ux%u",
                      (int)i, (int)rtd.Format, w, h);
    }
    if (om_dsv) {
      D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
      om_dsv->GetDesc(&dd);
      pos += snprintf(line + pos, sizeof(line) - (size_t)pos, " dsv=fmt%d", (int)dd.Format);
    }
    LogThrottled("mask-om", reshade::log::level::info, 20u, 60u, "%s", line);
  }

  // Build the appended set: [RT0, maskRT, RT1..RTn-1] (native OM views -> handles).
  reshade::api::resource_view rts[9] = {};
  uint32_t n = 0;
  auto to_rv = [](ID3D11RenderTargetView* v) {
    reshade::api::resource_view rv = {};
    rv.handle = reinterpret_cast<uintptr_t>(v);
    return rv;
  };
  rts[n++] = to_rv(om_rtvs[0]);
  rts[n++] = d->effect_mask_rtv;
  for (UINT i = 1; i < om_num && n < 8u; ++i)
    if (om_rtvs[i]) rts[n++] = to_rv(om_rtvs[i]);
  reshade::api::resource_view dsv = {};
  if (om_dsv) dsv.handle = reinterpret_cast<uintptr_t>(om_dsv);
  cmd_list->bind_render_targets_and_depth_stencil(n, rts, dsv);

  release_om();
}

// ── Per-object motion (Stage 1): dedicated 16-bit target ──
// The former hardcoded PER_OBJECT_MOTION_VS_HASHES list was removed: the
// generic DXBC patcher's patched_vs_by_hash map is now the single source of
// truth for "is this a patched per-object VS" in the diagnostics below.
// Create the full-res per-object motion target (r32g32b32a32_float, RT + SRV).
// 32-bit: the 16-bit target quantized prevNDC to ~0.6px steps at 1440p, which
// flickered frame-to-frame under jitter (shifting rasterization coverage made
// the quantized value step) -> DLAA accumulated the MV noise as shake. Full
// float32 removes the quantization entirely (matches the camera depth path).
static bool EnsureMotionTarget(reshade::api::device* dev, DeviceData* d, uint32_t w, uint32_t h) {
  if (d->motion_texture.handle) return true;
  if (!dev || !d) return false;
  reshade::api::resource_desc rd = {};
  rd.type = reshade::api::resource_type::texture_2d;
  rd.texture = {w, h, 1, 1, reshade::api::format::r32g32b32a32_float, 1};
  rd.heap = reshade::api::memory_heap::gpu_only;
  rd.usage = reshade::api::resource_usage::render_target | reshade::api::resource_usage::shader_resource;
  if (!dev->create_resource(rd, nullptr, reshade::api::resource_usage::render_target, &d->motion_texture)) return false;
  reshade::api::resource_view_desc rv(reshade::api::resource_view_type::texture_2d, reshade::api::format::r32g32b32a32_float, 0, 1, 0, 1);
  dev->create_resource_view(d->motion_texture, reshade::api::resource_usage::render_target, rv, &d->motion_rtv);
  dev->create_resource_view(d->motion_texture, reshade::api::resource_usage::shader_resource, rv, &d->motion_srv);
  return d->motion_rtv.handle && d->motion_srv.handle;
}

// Append the per-object motion RTV to character G-buffer draws (the patched PS
// writes o3/SV_TARGET3 = prevNDC + valid flag). The RTV goes at the END (index
// n), so the game's RT0..2 (color, normal, encoded-depth) are untouched — no
// corruption. 32-bit float: full prevNDC precision (no jitter-induced
// quantization flicker like the old 16-bit target). Cleared once per frame to a
// zero-flag sentinel.
// D3D11 preserves OM state across draws. Remove our slot-3 RTV before an
// unrelated draw so an unpatched material never inherits a fourth target.
static void RestoreAppendedMotionRtv(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d || !d->motion_rtv_appended || !d->motion_rtv.handle) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!ctx) return;
  ID3D11RenderTargetView* rtvs[8] = {};
  ID3D11DepthStencilView* dsv_native = nullptr;
  ctx->OMGetRenderTargets(8, rtvs, &dsv_native);
  auto release_om = [&]() {
    for (auto* rtv : rtvs) if (rtv) rtv->Release();
    if (dsv_native) dsv_native->Release();
  };
  UINT count = 0u;
  for (UINT i = 0u; i < 8u; ++i) if (rtvs[i]) count = i + 1u;
  auto* motion = reinterpret_cast<ID3D11RenderTargetView*>(d->motion_rtv.handle);
  if (count == 4u && rtvs[0] && rtvs[1] && rtvs[2] && rtvs[3] == motion) {
    reshade::api::resource_view rts[3] = {};
    for (uint32_t i = 0u; i < 3u; ++i) rts[i].handle = reinterpret_cast<uintptr_t>(rtvs[i]);
    reshade::api::resource_view dsv = {};
    if (dsv_native) dsv.handle = reinterpret_cast<uintptr_t>(dsv_native);
    cmd_list->bind_render_targets_and_depth_stencil(3u, rts, dsv);
  }
  d->motion_rtv_appended = false;
  release_om();
}

// Forward declaration: the evidence dumper is defined with the dump helpers.
static void WritePhasebDump(uint32_t hash, const void* code, size_t size, const char* suffix, bool force = false);

// Restore the original PS when the current native stage is the local lazy
// replacement. If the game has already bound a different PS, leave it alone.
static void RestorePhaseEPixelShader(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d || !d->phasee_active_original_ps) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!ctx) return;
  if (g_opt_ps_twin_track >= 0.5f && d->phasee_twin_binding_intact) {
    // OPT 13: no game pixel-pipeline bind was observed since our swap, so our
    // twin is still bound — put the original back directly (no PSGetShader).
    ctx->PSSetShader(d->phasee_active_original_ps, nullptr, 0u);
  } else {
    ID3D11PixelShader* current = nullptr;
    UINT class_count = 0u;
    ctx->PSGetShader(&current, nullptr, &class_count);
    if (current == d->phasee_active_patched_ps && class_count == 0u)
      ctx->PSSetShader(d->phasee_active_original_ps, nullptr, 0u);
    if (current) current->Release();
  }
  d->phasee_active_original_ps->Release();
  d->phasee_active_original_ps = nullptr;
  d->phasee_active_patched_ps = nullptr;
  d->phasee_active_ps_hash = 0u;
  d->phasee_twin_binding_intact = false;
}

// Build and bind a native PS twin only at a draw that has already proven the
// live VS/OM relationship. The hash is an identity lookup for captured DXBC,
// not an eligibility list; eligibility remains wholly structural at draw time.
static bool EnsureLazyPhaseEPixelShader(reshade::api::command_list* cmd_list,
                                        DeviceData* d, uint32_t original_hash) {
  if (!cmd_list || !d) return false;
  auto it = d->phasee_ps_candidates.find(original_hash);
  if (it == d->phasee_ps_candidates.end()) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  auto* dev = cmd_list->get_device();
  auto* native_dev = dev ? reinterpret_cast<ID3D11Device*>(dev->get_native()) : nullptr;
  if (!ctx || !native_dev) return false;

  if (d->phasee_active_original_ps) {
    bool already_active;
    if (g_opt_ps_twin_track >= 0.5f) {
      // OPT 13: our twin is still bound unless a game pixel-pipeline bind was
      // observed since the swap; the hash then names the same original twin.
      already_active = d->phasee_twin_binding_intact &&
                       d->phasee_active_ps_hash == original_hash;
    } else {
      ID3D11PixelShader* current = nullptr;
      UINT class_count = 0u;
      ctx->PSGetShader(&current, nullptr, &class_count);
      already_active = current == d->phasee_active_patched_ps && class_count == 0u && d->phasee_active_ps_hash == original_hash;
      if (current) current->Release();
    }
    if (already_active) return true;
    RestorePhaseEPixelShader(cmd_list, d);
  }

  auto& info = it->second;
  if (!info.native_patched && !info.patch_failed) {
    info.patched_bytecode = info.original_bytecode;
    senkiseki3::dxbc::PixelShaderPatchOptions options;
    options.constant_output = false;
    options.no_read = false;
    options.no_math = false;
    options.no_new_output = false;
    options.existing_velocity_carrier = true;
    const bool focus_ps = g_weapon_motion_debug > 0.5f && original_hash == 0xB493EE8Du;
    const bool patch_valid = senkiseki3::dxbc::PatchPerObjectPixelShader(
                                 info.patched_bytecode, &info.patched_hash, 0u, options)
                             && info.patched_hash != 0u && info.patched_hash != original_hash;
    WritePhasebDump(original_hash, info.original_bytecode.data(), info.original_bytecode.size(), ".ps", focus_ps);
    HRESULT create_result = E_FAIL;
    if (patch_valid) {
      WritePhasebDump(info.patched_hash, info.patched_bytecode.data(), info.patched_bytecode.size(), ".ps.patched", focus_ps);
      create_result = native_dev->CreatePixelShader(info.patched_bytecode.data(), info.patched_bytecode.size(),
                                                    nullptr, &info.native_patched);
    }
    if (!patch_valid || FAILED(create_result)) {
      const HRESULT removed_reason = native_dev->GetDeviceRemovedReason();
      if (g_weapon_motion_debug > 0.5f) {
        LogThrottled(ThrottleKey("weapon-ps-create-failed", original_hash).c_str(), reshade::log::level::warning, 1u, 0u,
                     "[DLAA] rigid ps-create f=%u ps=0x%08X patchValid=%d hr=0x%08X deviceReason=0x%08X",
                     d->frame_index, original_hash, static_cast<int>(patch_valid), static_cast<unsigned int>(create_result), static_cast<unsigned int>(removed_reason));
        if (FAILED(removed_reason) || create_result == DXGI_ERROR_DEVICE_REMOVED || create_result == DXGI_ERROR_DEVICE_RESET || create_result == DXGI_ERROR_DEVICE_HUNG) {
          FlushCrashRing(d);
        }
      }
      info.patched_bytecode.clear();
      info.patch_failed = true;
      MotionReportLog(reshade::log::level::warning,
                      "[DLAA] phaseE: lazy PS patch/create rejected; keeping the original PS.");
      return false;
    }
    char buf[192];
    snprintf(buf, sizeof(buf),
             "[DLAA] phaseE: lazy-created PS 0x%08X -> 0x%08X (%u B) const=%d noRead=%d noMath=%d noNewOut=%d",
             original_hash, info.patched_hash, (uint32_t)info.patched_bytecode.size(),
             (int)options.constant_output, (int)options.no_read, (int)options.no_math,
             (int)options.no_new_output);
    MotionReportLog(reshade::log::level::info, buf);
  }
  if (!info.native_patched) return false;

  ID3D11PixelShader* original = nullptr;
  UINT class_count = 0u;
  ctx->PSGetShader(&original, nullptr, &class_count);
  // Dynamic linkage is not used by the known G-buffer material path. Skip it
  // rather than losing class-instance state when substituting the PS.
  if (!original || class_count != 0u) {
    if (original) original->Release();
    return false;
  }
  ctx->PSSetShader(info.native_patched, nullptr, 0u);
  d->phasee_active_original_ps = original;  // retains PSGetShader's AddRef
  d->phasee_active_patched_ps = info.native_patched;
  d->phasee_active_ps_hash = original_hash;
  d->phasee_twin_binding_intact = true;
  return true;
}

// Phase E's generic, live OM gate. The DXBC gate guarantees the PS writes
// exactly o3; this verifies that the current draw has exactly RT0..2 and that
// all four targets are compatible before binding our dedicated RT3.
// ── Frame-burst context capture ──
// While a maxD spike from MaybeLogMotionFrameBurst has armed the context, the
// per-draw Phase B diagnostic lines switch from throttled to one-per-draw so
// the log names WHICH draw/key wrote the wrong MV region (the steady-state
// throttles hide the offending frame).
static bool DiagCtxActive(DeviceData* d) {
  return d && d->diag_ctx_until != 0u && d->frame_index <= d->diag_ctx_until;
}
static void MaybeAppendMotionRtvStrict(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  ScopedCpuTimer cpu_site(kCpuMotionRtv);
  const uint32_t vh = CurrentVsHash(cmd_list, d);
  const uint32_t ph = CurrentPsHash(cmd_list, d);
  const auto vit = d->patched_vs_by_hash.find(vh);
  const bool is_po_vs = vit != d->patched_vs_by_hash.end() && vit->second.emits_velocity;
  const bool is_phasee_candidate = d->phasee_ps_candidates.contains(ph);
  auto log_decision = [&](const char* reason) {
    if (g_weapon_motion_debug > 0.5f && vit != d->patched_vs_by_hash.end() && vit->second.is_rigid) {
      LogThrottled(ThrottleKeyStr("report-weapon-decision", (std::string(reason) + ":" + std::to_string(vh) + ":" + std::to_string(ph)).c_str()).c_str(),
                   reshade::log::level::info, 1u, 200u,
                   "[DLAA] rigid decision f=%u vs=0x%08X ps=0x%08X rtvs=%u emits=%d psCandidate=%d result=%s",
                   d->frame_index, vh, ph, d->last_rtv_count, (int)is_po_vs, (int)is_phasee_candidate, reason);
    }
    if (g_weapon_motion_debug > 0.5f && d->last_rtv_count == 3u && is_phasee_candidate) {
      auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
      ID3D11Buffer* vb = nullptr;
      UINT stride = 0u, offset = 0u;
      if (ctx) {
        ctx->IAGetVertexBuffers(0u, 1u, &vb, &stride, &offset);
      }
      if (!is_po_vs) {
        LogThrottled(ThrottleKey("weapon-unpatched", vh, ph).c_str(),
                     reshade::log::level::info, 1u, 0u,
                     "[DLAA] rigid candidate f=%u vs=0x%08X ps=0x%08X vb=0x%llX stride=%u offset=%u patched=%d emits=%d result=%s",
                     d->frame_index, vh, ph, (unsigned long long)(uintptr_t)vb, stride, offset,
                     (int)(vit != d->patched_vs_by_hash.end()), (int)is_po_vs, reason);
      }
      // Sample different candidate meshes on different frames so the debug
      // readbacks remain bounded even in scenes with hundreds of draws.
      const uint64_t sample_key = ((uint64_t)(uintptr_t)vb >> 4u) ^ ((uint64_t)vh << 32u) ^ ph;
      if (ctx && vb && (sample_key % 128u) == (d->frame_index % 128u)) {
        struct CandidateSample {
          uint64_t frame = 0u;
          uint64_t b0 = 0u;
          float world[12] = {};
          float root[12] = {};
          uint64_t pose_hash = 0u;
          uint32_t pose_count = 0u;
          uint32_t view_count = 0u;
          bool has_root = false;
        };
        static std::mutex sample_mutex;
        static std::unordered_map<uint64_t, CandidateSample> samples;
        static uint64_t sample_generation = 0u;
        static uint64_t budget_frame = UINT64_MAX;
        static uint32_t frame_samples = 0u;
        bool sample_this_draw = true;
        {
          std::lock_guard lock(sample_mutex);
          const uint64_t generation = g_character_report_generation.load();
          if (generation != sample_generation) {
            samples.clear();
            sample_generation = generation;
          }
          if (budget_frame != d->frame_index) {
            budget_frame = d->frame_index;
            frame_samples = 0u;
          }
          const auto previous = samples.find(sample_key);
          if (previous != samples.end() && previous->second.frame == d->frame_index) {
            sample_this_draw = false;
          }
          if (frame_samples >= 8u) {
            sample_this_draw = false;
          }
          if (sample_this_draw) {
            ++frame_samples;
          }
        }
        ID3D11Buffer* b0 = nullptr;
        if (sample_this_draw) {
          ctx->VSGetConstantBuffers(0u, 1u, &b0);
        }
        if (b0) {
          D3D11_BUFFER_DESC desc = {};
          b0->GetDesc(&desc);
          if (desc.ByteWidth >= 47u * 16u) {
            D3D11_BUFFER_DESC staging_desc = {};
            staging_desc.ByteWidth = desc.ByteWidth;
            staging_desc.Usage = D3D11_USAGE_STAGING;
            staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ID3D11Buffer* staging = nullptr;
            auto* native_device = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());
            const HRESULT staging_result = (native_device ? native_device->CreateBuffer(&staging_desc, nullptr, &staging) : E_POINTER);
            if (SUCCEEDED(staging_result)) {
              ctx->CopyResource(staging, b0);
              D3D11_MAPPED_SUBRESOURCE mapped = {};
              const HRESULT map_result = ctx->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped);
              if (SUCCEEDED(map_result)) {
                LogThrottled(ThrottleKey("weapon-scan-readback", vh, ph).c_str(),
                             reshade::log::level::info, 1u, 0u,
                             "[DLAA] rigid scan vs=0x%08X ps=0x%08X result=readback-ok; World c44 and VP c10 are hypotheses",
                             vh, ph);
                const auto* constants = static_cast<const float*>(mapped.pData);
                CandidateSample current;
                current.frame = d->frame_index;
                current.b0 = (uint64_t)(uintptr_t)b0;
                memcpy(current.world, constants + 44u * 4u, sizeof(current.world));
                float clip[4] = {};
                for (uint32_t row = 0u; row < 4u; ++row) {
                  const float* vp = constants + (10u + row) * 4u;
                  clip[row] = vp[0] * current.world[3] + vp[1] * current.world[7] + vp[2] * current.world[11] + vp[3];
                }
                ctx->Unmap(staging, 0u);
                ID3D11ShaderResourceView* bone_view = nullptr;
                const uint32_t bone_slot = (vit != d->patched_vs_by_hash.end() && !vit->second.is_rigid)
                                               ? vit->second.bone_game_slot
                                               : 0u;
                if (bone_slot < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT) {
                  ctx->VSGetShaderResources(bone_slot, 1u, &bone_view);
                }
                if (bone_view) {
                  ID3D11Resource* resource = nullptr;
                  bone_view->GetResource(&resource);
                  ID3D11Buffer* bone_buffer = nullptr;
                  if (resource && SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Buffer), (void**)&bone_buffer))) {
                    D3D11_BUFFER_DESC bone_desc = {};
                    bone_buffer->GetDesc(&bone_desc);
                    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
                    bone_view->GetDesc(&view_desc);
                    const bool buffer_view = view_desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFER || view_desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX;
                    const uint64_t first_element = (view_desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX)
                                                       ? view_desc.BufferEx.FirstElement
                                                       : view_desc.Buffer.FirstElement;
                    const uint64_t root_offset = first_element * 64u;
                    if (buffer_view && (bone_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) && bone_desc.StructureByteStride == 64u && root_offset + 64u <= bone_desc.ByteWidth) {
                      current.view_count = (view_desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX)
                                               ? view_desc.BufferEx.NumElements
                                               : view_desc.Buffer.NumElements;
                      const uint32_t available = (uint32_t)((bone_desc.ByteWidth - root_offset) / 64u);
                      const uint32_t pose_count = std::min(256u, std::min(current.view_count, available));
                      D3D11_BUFFER_DESC root_desc = {};
                      root_desc.ByteWidth = pose_count * 64u;
                      root_desc.Usage = D3D11_USAGE_STAGING;
                      root_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                      ID3D11Buffer* root_staging = nullptr;
                      if (pose_count > 0u && SUCCEEDED(native_device->CreateBuffer(&root_desc, nullptr, &root_staging))) {
                        const D3D11_BOX box = {(UINT)root_offset, 0u, 0u, (UINT)root_offset + root_desc.ByteWidth, 1u, 1u};
                        ctx->CopySubresourceRegion(root_staging, 0u, 0u, 0u, 0u, bone_buffer, 0u, &box);
                        D3D11_MAPPED_SUBRESOURCE root_mapping = {};
                        if (SUCCEEDED(ctx->Map(root_staging, 0u, D3D11_MAP_READ, 0u, &root_mapping))) {
                          memcpy(current.root, root_mapping.pData, sizeof(current.root));
                          const auto* bytes = static_cast<const uint8_t*>(root_mapping.pData);
                          current.pose_hash = 14695981039346656037ull;
                          for (uint32_t i = 0u; i < root_desc.ByteWidth; ++i) {
                            current.pose_hash = (current.pose_hash ^ bytes[i]) * 1099511628211ull;
                          }
                          current.pose_count = pose_count;
                          ctx->Unmap(root_staging, 0u);
                          current.has_root = true;
                          for (float value : current.root) {
                            current.has_root = current.has_root && std::isfinite(value);
                          }
                        }
                        root_staging->Release();
                      }
                    }
                    bone_buffer->Release();
                  }
                  if (resource) {
                    resource->Release();
                  }
                  bone_view->Release();
                }
                LogThrottled(ThrottleKey("weapon-scan-root", vh, ph, (uint32_t)current.has_root, bone_slot).c_str(),
                             reshade::log::level::info, 1u, 0u,
                             "[DLAA] rigid scan vs=0x%08X ps=0x%08X boneSlot=%u rootRead=%d",
                             vh, ph, bone_slot, (int)current.has_root);
                bool finite = true;
                for (float value : current.world) {
                  finite = finite && std::isfinite(value);
                }
                for (float value : clip) {
                  finite = finite && std::isfinite(value);
                }
                CandidateSample previous;
                bool have_previous = false;
                if (finite) {
                  std::lock_guard lock(sample_mutex);
                  const auto it = samples.find(sample_key);
                  if (it != samples.end()) {
                    previous = it->second;
                    have_previous = previous.frame < current.frame && previous.b0 == current.b0;
                  } else if (samples.size() >= 8192u) {
                    samples.clear();
                  }
                  samples[sample_key] = current;
                }
                if (have_previous) {
                  float transform_delta = 0.f;
                  float root_delta = 0.f;
                  for (uint32_t i = 0u; i < 12u; ++i) {
                    const float delta = current.world[i] - previous.world[i];
                    transform_delta += delta * delta;
                    if (current.has_root && previous.has_root) {
                      const float root_difference = current.root[i] - previous.root[i];
                      root_delta += root_difference * root_difference;
                    }
                  }
                  const bool pose_changed = current.pose_count > 0u && current.pose_count == previous.pose_count && current.pose_hash != previous.pose_hash;
                  if (transform_delta > 0.000001f || root_delta > 0.000001f || pose_changed) {
                    char line[900];
                    const bool projected = std::fabs(clip[3]) > 0.00001f;
                    snprintf(line, sizeof(line),
                             "[DLAA] rigid moving-candidate f=%u prevFrame=%llu vs=0x%08X ps=0x%08X vb=0x%llX b0=0x%llX stride=%u offset=%u patched=%d emits=%d result=%s assumedWorldC44=1 assumedVPc10=1 transformDelta=%.6f rootValid=%d rootSlot=%u rootDelta=%.6f poseChanged=%d poseRead=%u poseView=%u root=(%+.4f,%+.4f,%+.4f) origin=(%+.4f,%+.4f,%+.4f) prevOrigin=(%+.4f,%+.4f,%+.4f) projected=%d ndc=(%+.4f,%+.4f) clipW=%+.4f",
                             d->frame_index, (unsigned long long)previous.frame, vh, ph,
                             (unsigned long long)(uintptr_t)vb, (unsigned long long)(uintptr_t)b0, stride, offset,
                             (int)(vit != d->patched_vs_by_hash.end()), (int)is_po_vs, reason,
                             std::sqrt(transform_delta), (int)(current.has_root && previous.has_root), bone_slot,
                             std::sqrt(root_delta), (int)pose_changed, current.pose_count, current.view_count,
                             current.root[3], current.root[7], current.root[11],
                             current.world[3], current.world[7], current.world[11],
                             previous.world[3], previous.world[7], previous.world[11], (int)projected,
                             projected ? clip[0] / clip[3] : 0.f, projected ? clip[1] / clip[3] : 0.f, clip[3]);
                    MotionReportLog(reshade::log::level::info, line);
                  }
                }
              } else {
                const HRESULT removed_reason = native_device->GetDeviceRemovedReason();
                LogThrottled(ThrottleKey("weapon-scan-map-failed", vh, ph).c_str(),
                             reshade::log::level::warning, 1u, 0u,
                             "[DLAA] rigid scan f=%u vs=0x%08X ps=0x%08X result=map-failed hr=0x%08X deviceReason=0x%08X",
                             d->frame_index, vh, ph, static_cast<unsigned int>(map_result), static_cast<unsigned int>(removed_reason));
                if (FAILED(removed_reason) || map_result == DXGI_ERROR_DEVICE_REMOVED || map_result == DXGI_ERROR_DEVICE_RESET || map_result == DXGI_ERROR_DEVICE_HUNG) {
                  FlushCrashRing(d);
                }
              }
              staging->Release();
            } else {
              const HRESULT removed_reason = (native_device ? native_device->GetDeviceRemovedReason() : E_POINTER);
              uint64_t world_bytes = 0u;
              for (const auto& [snap_key, snap] : d->prev_world_snaps) {
                (void)snap_key;
                world_bytes += static_cast<uint64_t>(snap.size) * 2u * DeviceData::kRigidPrevWorldSlots;
              }
              uint64_t bone_bytes = 0u;
              for (const auto& [snap_key, snap] : d->prev_bone_snaps) {
                (void)snap_key;
                bone_bytes += static_cast<uint64_t>(snap.size) * 2u * DeviceData::kBoneSlots;
              }
              LogThrottled(ThrottleKey("weapon-scan-staging-failed", vh, ph).c_str(),
                           reshade::log::level::warning, 1u, 0u,
                           "[DLAA] rigid scan f=%u vs=0x%08X ps=0x%08X result=staging-allocation-failed bytes=%u hr=0x%08X deviceReason=0x%08X worldSnaps=%zu worldEstimatedBytes=%" PRIu64 " boneSnaps=%zu boneEstimatedBytes=%" PRIu64,
                           d->frame_index, vh, ph, staging_desc.ByteWidth, static_cast<unsigned int>(staging_result), static_cast<unsigned int>(removed_reason),
                           d->prev_world_snaps.size(), world_bytes, d->prev_bone_snaps.size(), bone_bytes);
              if (native_device && (FAILED(removed_reason) || staging_result == DXGI_ERROR_DEVICE_REMOVED || staging_result == DXGI_ERROR_DEVICE_RESET || staging_result == DXGI_ERROR_DEVICE_HUNG)) {
                FlushCrashRing(d);
              }
            }
          } else {
            LogThrottled(ThrottleKey("weapon-scan-small-cb", vh, ph).c_str(),
                         reshade::log::level::info, 1u, 0u,
                         "[DLAA] rigid scan vs=0x%08X ps=0x%08X result=cb0-too-small bytes=%u", vh, ph, desc.ByteWidth);
          }
          b0->Release();
        } else if (sample_this_draw) {
          LogThrottled(ThrottleKey("weapon-scan-no-cb", vh, ph).c_str(),
                       reshade::log::level::info, 1u, 0u,
                       "[DLAA] rigid scan vs=0x%08X ps=0x%08X result=no-cb0", vh, ph);
        }
      }
      if (vb) {
        vb->Release();
      }
    }
    if (g_char_motion_debug <= 0.5f || (!is_po_vs && !is_phasee_candidate && d->last_rtv_count != 3u)) return;
    LogThrottled(ThrottleKeyStr("report-motion-decision", (std::string(reason) + ":" + std::to_string(vh) + ":" + std::to_string(ph) + ":" + std::to_string(d->last_rtv_count)).c_str()).c_str(),
                 reshade::log::level::info, 1u, 200u,
                 "[DLAA] decision f=%u vs=0x%08X ps=0x%08X rtvs=%u patched=%d rigid=%d emits=%d psCandidate=%d result=%s",
                 d->frame_index, vh, ph, d->last_rtv_count, (int)(vit != d->patched_vs_by_hash.end()),
                 (int)(vit != d->patched_vs_by_hash.end() && vit->second.is_rigid),
                 (int)is_po_vs, (int)is_phasee_candidate, reason);
  };
  if (is_po_vs && !vit->second.is_rigid && !d->skinned_po_motion_valid) {
    log_decision("snapshot-rejected");
    RestoreAppendedMotionRtv(cmd_list, d);
    RestorePhaseEPixelShader(cmd_list, d);
    return;
  }

  if (PhasebDbgActive() && (is_po_vs || is_phasee_candidate)) {
    if (DiagCtxActive(d)) {
      char mline[256];
      snprintf(mline, sizeof(mline),
               "[DLAA] motion: draw vs=0x%08X ps=0x%08X rtvs=%u poVS=%d phaseECandidate=%d",
               vh, ph, d->last_rtv_count, (int)is_po_vs, (int)is_phasee_candidate);
      MotionReportLog(reshade::log::level::info, mline);
    } else {
      LogThrottled(ThrottleKey("motion-draw", vh, ph, d->last_rtv_count).c_str(),
                   reshade::log::level::info, 1u, 200u,
                   "[DLAA] motion: draw vs=0x%08X ps=0x%08X rtvs=%u poVS=%d phaseECandidate=%d",
                   vh, ph, d->last_rtv_count, (int)is_po_vs, (int)is_phasee_candidate);
    }
  }

  const bool eligible = g_phasee_enabled >= 0.5f && shader_injection.dlaa_per_object_motion >= 0.5f && d->motion_rtv.handle && is_po_vs && is_phasee_candidate;
  if (!eligible) {
    log_decision("ineligible");
    RestoreAppendedMotionRtv(cmd_list, d);
    RestorePhaseEPixelShader(cmd_list, d);
    return;
  }

  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  auto* motion_tex = reinterpret_cast<ID3D11Texture2D*>(d->motion_texture.handle);
  auto* motion_rtv = reinterpret_cast<ID3D11RenderTargetView*>(d->motion_rtv.handle);
  if (!ctx || !motion_tex || !motion_rtv) {
    log_decision("missing-native-target");
    return;
  }
  ID3D11RenderTargetView* rtvs[8] = {};
  ID3D11DepthStencilView* dsv_native = nullptr;
  ctx->OMGetRenderTargets(8, rtvs, &dsv_native);
  auto release_om = [&]() {
    for (auto* rtv : rtvs) if (rtv) rtv->Release();
    if (dsv_native) dsv_native->Release();
  };
  UINT count = 0u;
  for (UINT i = 0u; i < 8u; ++i) if (rtvs[i]) count = i + 1u;
  const bool already_appended = count == 4u && rtvs[0] && rtvs[1] && rtvs[2] && rtvs[3] == motion_rtv;
  if (!already_appended && (count != 3u || !rtvs[0] || !rtvs[1] || !rtvs[2])) {
    log_decision("render-target-count");
    release_om();
    RestoreAppendedMotionRtv(cmd_list, d);
    RestorePhaseEPixelShader(cmd_list, d);
    return;
  }

  bool compatible;
  if (g_opt_motion_rtv_cache >= 0.5f && d->motion_compat_valid &&
      d->motion_compat_target == motion_rtv &&
      d->motion_compat_rtvs[0] == rtvs[0] && d->motion_compat_rtvs[1] == rtvs[1] &&
      d->motion_compat_rtvs[2] == rtvs[2]) {
    // OPT 14: this exact live three-RTV set was already validated against this
    // motion target; RTV descriptors are immutable, so reuse the verdict.
    compatible = d->motion_compat_result;
  } else {
    D3D11_TEXTURE2D_DESC motion_desc = {};
    motion_tex->GetDesc(&motion_desc);
    compatible = motion_desc.Width != 0u && motion_desc.SampleDesc.Count == 1u;
    for (uint32_t i = 0u; compatible && i < 3u; ++i) {
      D3D11_RENDER_TARGET_VIEW_DESC view_desc = {};
      rtvs[i]->GetDesc(&view_desc);
      if (view_desc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D || view_desc.Texture2D.MipSlice != 0u) {
        compatible = false;
        break;
      }
      ID3D11Resource* resource = nullptr;
      rtvs[i]->GetResource(&resource);
      D3D11_RESOURCE_DIMENSION type = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      D3D11_TEXTURE2D_DESC target_desc = {};
      if (resource) {
        resource->GetType(&type);
        if (type == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
          static_cast<ID3D11Texture2D*>(resource)->GetDesc(&target_desc);
        resource->Release();
      }
      if (type != D3D11_RESOURCE_DIMENSION_TEXTURE2D ||
          target_desc.Width != motion_desc.Width || target_desc.Height != motion_desc.Height ||
          target_desc.SampleDesc.Count != motion_desc.SampleDesc.Count ||
          target_desc.SampleDesc.Quality != motion_desc.SampleDesc.Quality)
        compatible = false;
    }
    if (g_opt_motion_rtv_cache >= 0.5f) {
      d->motion_compat_rtvs[0] = rtvs[0];
      d->motion_compat_rtvs[1] = rtvs[1];
      d->motion_compat_rtvs[2] = rtvs[2];
      d->motion_compat_target = motion_rtv;
      d->motion_compat_result = compatible;
      d->motion_compat_valid = true;
    }
  }
  if (!compatible) {
    log_decision("render-target-incompatible");
    release_om();
    RestoreAppendedMotionRtv(cmd_list, d);
    RestorePhaseEPixelShader(cmd_list, d);
    return;
  }

  // This is the first point at which the PS has proven its actual use: a
  // velocity-emitting VS and the exact live three-target G-buffer. Only now
  // create/bind its patched twin; non-character uses always run the original.
  if (!EnsureLazyPhaseEPixelShader(cmd_list, d, ph)) {
    log_decision("pixel-shader-patch-failed");
    release_om();
    RestoreAppendedMotionRtv(cmd_list, d);
    RestorePhaseEPixelShader(cmd_list, d);
    return;
  }

  if (!d->motion_cleared_this_frame) {
    const float clear[4] = {0.f, 0.f, 0.f, 0.f};
    cmd_list->clear_render_target_view(d->motion_rtv, clear);
    d->motion_cleared_this_frame = true;
  }
  if (already_appended) {
    log_decision("appended");
    d->motion_rtv_appended = true;
    release_om();
    return;
  }

  log_decision("appended");
  if (PhasebDbgActive())
    LogThrottled(ThrottleKey("motion-append", vh, ph, 3u).c_str(),
                 reshade::log::level::info, 1u, 200u,
                 "[DLAA] motion: APPEND vs=0x%08X ps=0x%08X rtvs=3", vh, ph);
  reshade::api::resource_view rts[4] = {};
  for (uint32_t i = 0u; i < 3u; ++i) rts[i].handle = reinterpret_cast<uintptr_t>(rtvs[i]);
  rts[3] = d->motion_rtv;
  reshade::api::resource_view dsv = {};
  if (dsv_native) dsv.handle = reinterpret_cast<uintptr_t>(dsv_native);
  cmd_list->bind_render_targets_and_depth_stencil(4u, rts, dsv);
  d->motion_rtv_appended = true;
  release_om();
}

// ── Phase B runtime ──
// Lazily create the native 64-byte dynamic cbuffer that holds the UNJITTERED
// previous-frame ViewProjection for patched VSs' prevVP slot. vs_4_1 has only
// 14 cbuffer slots (b0..b13), so the patcher picks a FREE slot per shader
// (typically b1); we bind this buffer there at draw time.
static bool EnsurePrevVpCb(reshade::api::device* dev, DeviceData* d) {
  if (!dev || !d) return false;
  if (d->prev_vp_cb) return true;
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd) return false;
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = 64u;  // 4 x float4 (prevViewProj)
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  if (FAILED(nd->CreateBuffer(&bd, nullptr, &d->prev_vp_cb))) return false;
  return d->prev_vp_cb != nullptr;
}

// Lazily create the addon-owned prev-bone StructuredBuffer + SRV (stride 64,
// like the game's bone buffers). The patched VS reads it at its t# slot with
// ld_structured t#,64, so a VALID structured buffer must ALWAYS be bound there.
// We bind OUR identity placeholder instead of re-binding the game's slot-0 VS
// SRV: for some passes slot 0 is NOT a bone buffer (e.g. a texture), and
// feeding a texture to ld_structured is a descriptor-kind mismatch that TDRs
// the GPU. Phase D will copy real previous-frame bones into this buffer.
static bool EnsurePrevBonesSrv(reshade::api::device* dev, DeviceData* d) {
  if (!dev || !d) return false;
  if (d->prev_bones_srv) return true;
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd) return false;
  // 256 bones of identity (stride 64; the game's skinning uses the 3 columns at
  // bytes 0/16/32 and the patcher drops the 4th). Out-of-bounds reads clamp to
  // zero in D3D11, so a small buffer is safe.
  std::vector<float> identity(256u * 16u, 0.f);
  for (uint32_t b = 0u; b < 256u; ++b) {
    identity[b * 16u + 0u] = 1.f;   // row0 (byte 0)  -> pos.x
    identity[b * 16u + 5u] = 1.f;   // row1 (byte 16) -> pos.y
    identity[b * 16u + 10u] = 1.f;  // row2 (byte 32) -> pos.z
    identity[b * 16u + 15u] = 1.f;  // row3 (byte 48, unused by the patcher)
  }
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = (UINT)(identity.size() * sizeof(float));
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  bd.StructureByteStride = 64u;
  D3D11_SUBRESOURCE_DATA init = {identity.data(), 0u, 0u};
  if (FAILED(nd->CreateBuffer(&bd, &init, &d->prev_bones_buffer))) return false;
  D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
  sd.Format = DXGI_FORMAT_UNKNOWN;
  sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
  sd.BufferEx.FirstElement = 0u;
  sd.BufferEx.NumElements = 256u;
  if (FAILED(nd->CreateShaderResourceView(d->prev_bones_buffer, &sd, &d->prev_bones_srv))) {
    d->prev_bones_buffer->Release();
    d->prev_bones_buffer = nullptr;
    return false;
  }
  return d->prev_bones_srv != nullptr;
}

// ── Phase D: per-instance prev-bone snapshot registry ──
// Find (or create) the addon-owned cur/prev snapshot pair for a character
// INSTANCE (key = composite of the per-object b0 cbuffer handle + VB slot0
// handle). Each snap holds a cur buffer (draw-time capture of THIS frame's
// bones) and a prev buffer (promoted from cur at present; bound to the patched
// VS so it re-skins with the PREVIOUS frame's bones). Returns the snap, or
// nullptr on allocation failure. Bounded (LRU evicts the least-recently-used).
static DeviceData::PrevBoneSnap* EnsurePrevBoneSnap(reshade::api::device* dev, DeviceData* d,
                                                    uint64_t key, uint32_t bytes) {
  if (!dev || !d || key == 0u || bytes == 0u) return nullptr;
  // Existing snap for this instance, same size?
  auto it = d->prev_bone_snaps.find(key);
  if (it != d->prev_bone_snaps.end()) {
    if (it->second.size == bytes) return &it->second;
    // Size changed (rare): release and recreate below.
    for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
      if (it->second.cur_srv[s]) it->second.cur_srv[s]->Release();
      if (it->second.cur_buffer[s]) it->second.cur_buffer[s]->Release();
      if (it->second.prev_srv[s]) it->second.prev_srv[s]->Release();
      if (it->second.prev_buffer[s]) it->second.prev_buffer[s]->Release();
    }
    d->prev_bone_snaps.erase(it);
    d->bone_group_index_dirty = true;
  }
  // LRU evict when at capacity. Raised 512 -> 4096: the boneTopology diagnostic
  // showed ~768 distinct bone buffers with the key space pinned at the old 512
  // cap — every new key evicted+recreated an older snapshot, and each recreation
  // served identity-content prev for a frame or two (bind-pose garbage MVs ->
  // intermittent shaking). At 4096 the active set never churns (each snap is
  // ~2*K * bytes = 8 * bytes with K=4; ~16KB typical -> ~128KB/snap. The
  // ~768-buffer active set is ~96MB, and the 4096 LRU cap bounds the worst case
  // (~512MB) — matches the rigid path's K-slot footprint).
  if (d->prev_bone_snaps.size() >= 4096u) {
    uint64_t oldest = UINT64_MAX;
    uint64_t oldest_key = 0u;
    for (auto& [k, s] : d->prev_bone_snaps) {
      if (s.last_draw_frame < oldest) {
        oldest = s.last_draw_frame;
        oldest_key = k;
      }
    }
    auto& o = d->prev_bone_snaps[oldest_key];
    for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
      if (o.cur_srv[s]) o.cur_srv[s]->Release();
      if (o.cur_buffer[s]) o.cur_buffer[s]->Release();
      if (o.prev_srv[s]) o.prev_srv[s]->Release();
      if (o.prev_buffer[s]) o.prev_buffer[s]->Release();
    }
    d->prev_bone_snaps.erase(oldest_key);
    d->bone_group_index_dirty = true;
  }
  // Create the cur/prev pair (DEFAULT structured buffers, same size + SRVs).
  // Both start as identity bone matrices so frame 0's prev is the safe bind-pose
  // placeholder (never uninitialized garbage bones in the first draw).
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd) return nullptr;
  DeviceData::PrevBoneSnap snap;
  auto create_pair = [&](ID3D11Buffer** buf, ID3D11ShaderResourceView** srv) -> bool {
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = bytes;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = 64u;
    // Identity bone matrices (bytes/64 elements, each = 4x4 identity).
    std::vector<uint8_t> identity(bytes, 0);
    for (uint32_t i = 0; i < bytes / 64u; ++i) {
      float* m = reinterpret_cast<float*>(identity.data() + (size_t)i * 64u);
      m[0] = m[5] = m[10] = m[15] = 1.f;
    }
    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem = identity.data();
    init.SysMemPitch = bytes;
    init.SysMemSlicePitch = 0u;
    if (FAILED(nd->CreateBuffer(&bd, &init, buf))) return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = DXGI_FORMAT_UNKNOWN;
    sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    sd.BufferEx.FirstElement = 0u;
    sd.BufferEx.NumElements = bytes / 64u;
    if (FAILED(nd->CreateShaderResourceView(*buf, &sd, srv))) {
      (*buf)->Release();
      *buf = nullptr;
      return false;
    }
    return true;
  };
  for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s)
    if (!create_pair(&snap.cur_buffer[s], &snap.cur_srv[s])) {
      for (uint32_t j = 0u; j < s; ++j) {
        if (snap.cur_srv[j]) snap.cur_srv[j]->Release();
        if (snap.cur_buffer[j]) snap.cur_buffer[j]->Release();
      }
      return nullptr;
    }
  for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s)
    if (!create_pair(&snap.prev_buffer[s], &snap.prev_srv[s])) {
      for (uint32_t j = 0u; j < s; ++j) {
        if (snap.prev_srv[j]) snap.prev_srv[j]->Release();
        if (snap.prev_buffer[j]) snap.prev_buffer[j]->Release();
      }
      for (uint32_t j = 0u; j < DeviceData::kBoneSlots; ++j) {
        if (snap.cur_srv[j]) snap.cur_srv[j]->Release();
        if (snap.cur_buffer[j]) snap.cur_buffer[j]->Release();
      }
      return nullptr;
    }
  snap.size = bytes;
  snap.serial = ++d->bone_snap_serial;
  snap.last_draw_frame = 0u;
  d->prev_bone_snaps.emplace(key, snap);
  d->bone_group_index_dirty = true;
  return &d->prev_bone_snaps[key];
}

// ── Phase W: rigid (weapon) prev-World cbuffer helpers ──
// Lazily create the 64-byte IDENTITY cbuffer placeholder. The patched rigid VS
// ALWAYS reads cb#prevWorld (4 registers), so a valid cbuffer must be bound there
// on every rigid draw even when per-object motion is off (reading an unbound slot
// TDRs the GPU). Real prev-World snapshots replace it when capture is active.
static bool EnsurePrevWorldCb(reshade::api::device* dev, DeviceData* d) {
  if (!dev || !d) return false;
  if (d->prev_world_identity_cb) return true;
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd) return false;
  // The patched rigid VS reads cb#w[world_elem..+2] (c44..c46), so this always-bind
  // placeholder must be at least that large. 2048 bytes (128 regs) covers every
  // _Globals cbuffer. Content matters: each register is (0,0,0,1e30), a far-translation
  // sentinel so the patched VS nearest-match reject falls back to the current transform.
  std::vector<float> init_data(512u, 0.f);
  for (size_t i = 3u; i < init_data.size(); i += 4u) {
    init_data[i] = 1e30f;
  }
  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = 2048u;
  bd.Usage = D3D11_USAGE_DEFAULT;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  D3D11_SUBRESOURCE_DATA init = {init_data.data(), 0u, 0u};
  if (FAILED(nd->CreateBuffer(&bd, &init, &d->prev_world_identity_cb))) return false;
  return d->prev_world_identity_cb != nullptr;
}

// Find (or create) the cur/prev FULL-b0 snapshot for a rigid instance. The
// snapshot stores the game's entire per-object _Globals cbuffer (so the World
// matrix sits at the SAME offset c44 as the game's b0), captured via CopyResource
// like the bone path — NOT CopySubresourceRegion, which proved unreliable on
// constant-buffer sources (it left the snapshot at identity -> huge wrong MVs).
// Bounded (LRU eviction), mirroring EnsurePrevBoneSnap.
static DeviceData::PrevWorldSnap* EnsurePrevWorldSnap(reshade::api::device* dev, DeviceData* d,
                                                      uint64_t key, uint32_t bytes) {
  if (!dev || !d || key == 0u || bytes == 0u) return nullptr;
  auto it = d->prev_world_snaps.find(key);
  if (it != d->prev_world_snaps.end()) {
    if (it->second.size == bytes) return &it->second;
    for (auto* cb : it->second.cur_buffer)
      if (cb) cb->Release();
    for (auto* cb : it->second.prev_buffer)
      if (cb) cb->Release();
    d->prev_world_snaps.erase(it);
  }
  if (d->prev_world_snaps.size() >= 4096u) {
    uint64_t oldest = UINT64_MAX, oldest_key = 0u;
    for (auto& [k, s] : d->prev_world_snaps)
      if (s.last_draw_frame < oldest) { oldest = s.last_draw_frame; oldest_key = k; }
    auto& o = d->prev_world_snaps[oldest_key];
    for (auto* cb : o.cur_buffer)
      if (cb) cb->Release();
    for (auto* cb : o.prev_buffer)
      if (cb) cb->Release();
    d->prev_world_snaps.erase(oldest_key);
  }
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!nd) return nullptr;
  DeviceData::PrevWorldSnap snap;
  auto create_cb = [&](ID3D11Buffer** buf) -> bool {
    // Zero-filled full-b0 buffer. The first draw's staleness guard forces
    // prev=cur anyway, so the initial content is irrelevant.
    std::vector<uint8_t> zeros(bytes, 0);
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = bytes;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA init = {zeros.data(), 0u, 0u};
    return SUCCEEDED(nd->CreateBuffer(&bd, &init, buf));
  };
  for (uint32_t s = 0u; s < DeviceData::kRigidPrevWorldSlots; ++s) {
    if (!create_cb(&snap.cur_buffer[s])) {
      for (uint32_t j = 0u; j < s; ++j)
        if (snap.cur_buffer[j]) snap.cur_buffer[j]->Release();
      for (auto* cb : snap.prev_buffer)
        if (cb) cb->Release();
      return nullptr;
    }
  }
  for (uint32_t s = 0u; s < DeviceData::kRigidPrevWorldSlots; ++s) {
    if (!create_cb(&snap.prev_buffer[s])) {
      for (uint32_t j = 0u; j < s; ++j)
        if (snap.prev_buffer[j]) snap.prev_buffer[j]->Release();
      for (auto* cb : snap.cur_buffer)
        if (cb) cb->Release();
      return nullptr;
    }
  }
  snap.size = bytes;
  snap.last_draw_frame = 0u;
  d->prev_world_snaps.emplace(key, snap);
  return &d->prev_world_snaps[key];
}

// Phase W diagnostic: read back the game's CURRENT World (b0) and every prev
// slot's translation, then log them. Decisive check for the same-mesh instance
// fix: with K round-robin prev slots the nearest-translation selection must see
// each instance's own previous World among prev0..prev3. Mirrors DumpBoneFirstMat.
static void LogRigidWorldSnap(reshade::api::command_list* cmd_list, DeviceData* d,
                              ID3D11Buffer* b0, ID3D11Buffer* vb0,
                              ID3D11Buffer* const* prev_bufs, uint32_t prev_count,
                              uint64_t base, uint64_t key, uint32_t world_elem) {
  if (!PhasebDbgActive() && g_weapon_motion_debug <= 0.5f) return;
  static std::mutex sample_mutex;
  static std::unordered_map<uint64_t, uint64_t> last_dump_frame;
  static uint64_t generation = 0u;
  static uint64_t last_weapon_sample_frame = UINT64_MAX;
  {
    std::lock_guard lock(sample_mutex);
    const uint64_t current_generation = g_character_report_generation.load();
    if (generation != current_generation) {
      last_dump_frame.clear();
      generation = current_generation;
      last_weapon_sample_frame = UINT64_MAX;
    }
    const auto it = last_dump_frame.find(key);
    if (it != last_dump_frame.end() && d->frame_index - it->second < 120u) return;
    if (g_weapon_motion_debug > 0.5f && last_weapon_sample_frame == d->frame_index) return;
    if (g_weapon_motion_debug > 0.5f) {
      last_weapon_sample_frame = d->frame_index;
    }
    last_dump_frame[key] = d->frame_index;
  }
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  auto* ndev = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());
  if (!ctx || !ndev) return;
  // Copy the entire constant buffer; partial copies from this source have not
  // been reliable on this path. Read the first three World rows after mapping.
  const uint32_t byte_off = world_elem * 16u;
  auto read_world = [&](ID3D11Buffer* src, float out[12]) {
    if (!src) return false;
    D3D11_BUFFER_DESC sbd = {};
    src->GetDesc(&sbd);
    if (byte_off + 48u > sbd.ByteWidth) return false;
    D3D11_BUFFER_DESC sd = {};
    sd.ByteWidth = sbd.ByteWidth;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Buffer* st = nullptr;
    if (FAILED(ndev->CreateBuffer(&sd, nullptr, &st))) return false;
    ctx->CopyResource(st, src);
    D3D11_MAPPED_SUBRESOURCE m = {};
    bool ok = SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &m));
    if (ok) {
      memcpy(out, static_cast<const uint8_t*>(m.pData) + byte_off, 48u);
      ctx->Unmap(st, 0);
      for (uint32_t i = 0u; i < 12u; ++i) ok = ok && std::isfinite(out[i]);
    }
    st->Release();
    return ok;
  };
  float gw[12] = {};
  float pw[4][12] = {};
  uint32_t mask = read_world(b0, gw) ? 1u : 0u;
  for (uint32_t s = 0u; s < prev_count && s < 4u; ++s) {
    if (read_world(prev_bufs[s], pw[s])) mask |= 2u << s;
  }
  int selected = -1;
  float best = FLT_MAX;
  float rotation = 0.f;
  if (prev_count >= 4u && (mask & 0x1fu) == 0x1fu) {
    for (uint32_t s = 0u; s < prev_count && s < 4u; ++s) {
      if ((mask & (2u << s)) == 0u) continue;
      float distance = 0.f;
      float rotation_difference = 0.f;
      for (uint32_t row = 0u; row < 3u; ++row) {
        const float delta = pw[s][row * 4u + 3u] - gw[row * 4u + 3u];
        distance += delta * delta;
        for (uint32_t col = 0u; col < 3u; ++col) {
          const float r = pw[s][row * 4u + col] - gw[row * 4u + col];
          rotation_difference += r * r;
        }
      }
      if (distance < best) {
        selected = (int)s;
        best = distance;
        rotation = rotation_difference;
      }
    }
  }
  char line[1024];
  // game=(..) then prev0=(..) prev1=(..) prev2=(..) prev3=(..)
  snprintf(line, sizeof(line),
           "[DLAA] phaseW world f=%u vs=0x%08X ps=0x%08X b0=0x%llX vb=0x%llX key=0x%llX readbackMask=0x%X predictedSlot=%d distance=%.5f rotationDelta=%.5f game=(%+.4f,%+.4f,%+.4f) prev0=(%+.4f,%+.4f,%+.4f) prev1=(%+.4f,%+.4f,%+.4f) prev2=(%+.4f,%+.4f,%+.4f) prev3=(%+.4f,%+.4f,%+.4f)",
           d->frame_index, CurrentVsHash(cmd_list, d), CurrentPsHash(cmd_list, d),
           (unsigned long long)(uintptr_t)b0, (unsigned long long)(uintptr_t)vb0,
           (unsigned long long)key, mask, selected, selected >= 0 ? std::sqrt(best) : -1.f, std::sqrt(rotation),
           gw[3], gw[7], gw[11],
           pw[0][3], pw[0][7], pw[0][11], pw[1][3], pw[1][7], pw[1][11],
           pw[2][3], pw[2][7], pw[2][11], pw[3][3], pw[3][7], pw[3][11]);
  MotionReportLog(reshade::log::level::info, line);
}

// ── Phase B diagnostic: motion-buffer content readback ──
// Decisive check for "per-object shows nothing": sample the ACTUAL per-object
// encode source — the dedicated Phase E motion RTV (r32g32b32a32_float) — and
// report what the
// velocity compute would decode. A center crop is copied to staging at present;
// it is mapped one throttle tick later (the GPU has finished by then) and each
// pixel is categorized:
//   noData    = code == 0                  (cleared sentinel / never written)
//   zeroVel   = E ~ 0.5                    (per-object wrote, delta ~ 0)
//   pos / neg = real per-object MV         (E in (0,0.5) or (0.5,1))
//   clampMax  = E ~ 1                      (encode clamped at the + range)
// avgSpeed is the mean decoded velocity magnitude in pixels. Gated by
// DLAAPhaseBDebugLogging + DLAAPerObjectMotion >= Per-Object.
//
// Phase E carrier: the per-object encode lives in the dedicated motion RTV
// (r32g32b32a32_float), written by the patched PS at o3/SV_TARGET3.
static ID3D11Texture2D* ResolveMotionSourceTexture(DeviceData* d) {
  // Phase E carrier: the per-object encode lives in the dedicated motion RTV.
  if (d->motion_texture.handle)
    return reinterpret_cast<ID3D11Texture2D*>(d->motion_texture.handle);
  return nullptr;
}

static void MaybeLogMotionBuffer(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  auto* src = ResolveMotionSourceTexture(d);
  if (!src) return;
  if (shader_injection.dlaa_per_object_motion < 0.5f) return;
  if (shader_injection.dlaa_phaseb_debug_logging <= 0.5f && g_weapon_motion_debug <= 0.5f) return;
  auto* dev = cmd_list->get_device();
  auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!dev || !cl || !nd) return;
  if (d->frame_index - d->motion_dump_last_issue < 60u) return;  // ~1x/sec
  const uint32_t sampled_frame = d->motion_dump_last_issue;
  d->motion_dump_last_issue = d->frame_index;

  D3D11_TEXTURE2D_DESC sd = {};
  src->GetDesc(&sd);
  constexpr UINT kDw = 384u, kDh = 216u;  // center crop (~27% x 30% at 1440p)
  if (sd.Width < kDw || sd.Height < kDh) return;

  // Full-res staging so we can also scan for data OUTSIDE the center crop
  // (the character may simply not be centered in the 384x216 box). Staging
  // format must MATCH the source (D3D11 copies require identical formats).
  if (d->motion_dump_staging) {
    D3D11_TEXTURE2D_DESC sd2 = {};
    d->motion_dump_staging->GetDesc(&sd2);
    if (sd2.Width != sd.Width || sd2.Height != sd.Height || sd2.Format != sd.Format) {
      d->motion_dump_staging->Release();
      d->motion_dump_staging = nullptr;
    }
  }
  if (!d->motion_dump_staging) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = sd.Width; td.Height = sd.Height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = sd.Format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(nd->CreateTexture2D(&td, nullptr, &d->motion_dump_staging))) return;
  }

  // Read back the frame issued a throttle tick ago (the GPU finished it long ago).
  if (d->motion_dump_pending) {
    D3D11_MAPPED_SUBRESOURCE m = {};
    if (SUCCEEDED(cl->Map(d->motion_dump_staging, 0, D3D11_MAP_READ, 0, &m))) {
      const uint8_t* p = static_cast<const uint8_t*>(m.pData);
      const double wp = (double)sd.Width * 0.5, hp = (double)sd.Height * 0.5;
      // Format-aware texel read (float target = raw values; unorm target =
      // normalized bytes). Both decode with round(ch*256) in decode_px below.
      auto read_texel = [&](UINT x, UINT y, float out[4]) {
        if (sd.Format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
          const float* q = reinterpret_cast<const float*>(p + (size_t)y * m.RowPitch) + (size_t)x * 4u;
          out[0] = q[0]; out[1] = q[1]; out[2] = q[2]; out[3] = q[3];
        } else {
          const uint8_t* q = p + (size_t)y * m.RowPitch + (size_t)x * 4u;
          out[0] = q[0] / 255.f; out[1] = q[1] / 255.f; out[2] = q[2] / 255.f; out[3] = q[3] / 255.f;
        }
      };
      // ── Readback decode fix: the OLD classifier binned pixels by the COMBINED
      // 24-bit code `e = code/16777216` and called `e in [0.49,0.51]` zeroVel.
      // That band only bounds Ix — a large Iy (a vertical per-object delta in
      // normal mode, or a displaced prev skin in VelDebug mode 6) still reads as
      // "clean", hiding the real per-object MVs (the flashing yellow/purple HSV
      // regions). We now decode Ix/Iy SEPARATELY and classify by the ACTUAL
      // value. Returns the pixel-space speed in px (normal mode: real delta;
      // mode 6: prev-skin NDC.x displacement), <0 for noData/clampMax. ──
      auto decode_px = [&](const float* q, double* dx, double* dy) -> double {
        if (g_phasee_enabled >= 0.5f) {
          if (q[3] < 0.5f) {
            *dx = 0.0;
            *dy = 0.0;
            return -1.0;
          }
          *dx = (double)q[0] * wp;
          *dy = -(double)q[1] * hp;
          return std::sqrt(*dx * *dx + *dy * *dy);
        }
        const double code = std::round((double)q[0] * 256.0) * 65536.0 + std::round((double)q[1] * 256.0) * 256.0 + std::round((double)q[2] * 256.0);
        if (code <= 0.5) {
          *dx = 0.0;
          *dy = 0.0;
          return -1.0;
        }  // noData
        const double e = code / 16777216.0;
        const bool mode6 = (g_phaseb_vel_debug > 5.5f && g_phaseb_vel_debug < 6.5f);
        // clampMax only applies to the DELTA encode (S range clamp); in mode 6
        // the full +-1 NDC range is a legitimate position, not a clamp.
        if (!mode6 && e >= 0.99) {
          *dx = 0.0;
          *dy = 0.0;
          return -2.0;
        }
        const double ix = std::floor(code / 4096.0);
        const double iy = code - ix * 4096.0;
        if (mode6) {
          // VelDebug 6: Ix = curNDC.x, Iy = prevNDC.x (4095-scale). The useful
          // signal is the PREV-skin displacement from the current skin.
          const double prev_ndc_x = (iy / 4095.0) * 2.0 - 1.0;
          *dx = prev_ndc_x * wp;  // prevNDC.x -> px from screen center
          *dy = 0.0;
          return std::fabs(*dx);
        }
        // FIX 1c (encode re-center): delta = E - 0.75 (S=1 both modes).
        const double vx = (ix / 4096.0) - 0.75;
        const double vy = (iy / 4096.0) - 0.75;
        *dx = vx * wp;
        *dy = -vy * hp;
        return std::sqrt(*dx * *dx + *dy * *dy);
      };
      // ── Full-texture sampled scan (every 4th pixel): does ANY pixel hold
      // per-object data, and where is the strongest signal? If this is 100%
      // noData everywhere, the writes never land (blend mask / swap issue);
      // if it shows data outside the crop, the center-box assumption is wrong. ──
      uint64_t n_no = 0, n_zero = 0, n_pos = 0, n_neg = 0, n_max = 0;
      uint64_t n_a1 = 0, n_a0 = 0, n_a_other = 0;
      double best_speed = 0.0;
      UINT best_x = 0, best_y = 0;
      float max_r = 0.f, max_g = 0.f, max_b = 0.f, max_a = 0.f;
      // Bounding box + centroid of the alpha=1 pixels (packer writes) so we can
      // tell WHERE on screen the swap actually landed — the center crop can miss
      // the character if it isn't at screen center.
      UINT a_min_x = sd.Width, a_min_y = sd.Height, a_max_x = 0u, a_max_y = 0u;
      uint64_t a_cx = 0, a_cy = 0;
      uint32_t tile_written[8][8] = {};
      uint32_t tile_rejected[8][8] = {};
      uint32_t tile_moving[8][8] = {};
      constexpr UINT sx = 4u, sy = 4u;
      for (UINT y = 0; y < sd.Height; y += sy) {
        for (UINT x = 0; x < sd.Width; x += sx) {
          float q[4];
          read_texel(x, y, q);
          if (g_weapon_motion_debug > 0.5f && g_phasee_enabled >= 0.5f && q[3] > 0.5f) {
            const UINT tx = std::min(7u, (UINT)((uint64_t)x * 8u / sd.Width));
            const UINT ty = std::min(7u, (UINT)((uint64_t)y * 8u / sd.Height));
            ++tile_written[ty][tx];
            const float dx = q[0] * (float)wp;
            const float dy = -q[1] * (float)hp;
            if (!std::isfinite(dx) || !std::isfinite(dy) || std::max(std::fabs(q[0]), std::fabs(q[1])) >= 4.f || std::max(std::fabs(dx), std::fabs(dy)) >= 1000.f) {
              ++tile_rejected[ty][tx];
            } else if (std::sqrt(dx * dx + dy * dy) >= g_phase_mv_threshold_object) {
              ++tile_moving[ty][tx];
            }
          }
          if (q[0] > max_r) max_r = q[0];
          if (q[1] > max_g) max_g = q[1];
          if (q[2] > max_b) max_b = q[2];
          if (q[3] > max_a) max_a = q[3];
          if (q[3] >= 0.99f) {
            n_a1++;
            if (x < a_min_x) a_min_x = x;
            if (x > a_max_x) a_max_x = x;
            if (y < a_min_y) a_min_y = y;
            if (y > a_max_y) a_max_y = y;
            a_cx += x;
            a_cy += y;
          } else if (q[3] <= 0.01f)
            n_a0++;
          else
            n_a_other++;
          // FIX 1b: match the compute's alpha validity gate — the motion RTV is
          // full-screen (background depth has alpha=0); only the packer's
          // o2.w=1 pixels (the character) are per-object candidates.
          if (q[3] < 0.5f) {
            n_no++;
            continue;
          }
          double dx = 0.0, dy = 0.0;
          const double sp = decode_px(q, &dx, &dy);
          if (sp < -0.5) {
            if (sp < -1.5)
              n_max++;
            else
              n_no++;
            continue;
          }
          if (sp < 1.0) {
            n_zero++;
            continue;
          }  // truly sub-pixel (<1px)
          if (std::fabs(dx) >= std::fabs(dy)) {
            if (dx >= 0.0)
              n_pos++;
            else
              n_neg++;
          } else {
            if (dy >= 0.0)
              n_pos++;
            else
              n_neg++;
          }
          if (sp > best_speed) {
            best_speed = sp;
            best_x = x;
            best_y = y;
          }
        }
      }
      const uint64_t ftotal = ((uint64_t)(sd.Height / sy)) * (uint64_t)(sd.Width / sx);
      char fbuf[400];
      snprintf(fbuf, sizeof(fbuf),
               "[DLAA] motionBufFull: %ux%u noData=%u%% zeroVel=%u%% pos=%u%% "
               "neg=%u%% clampMax=%u%% bestSpeed=%.2fpx@(%u,%u) maxRaw=(%.3f,%.3f,%.3f) "
               "alpha1=%u%% alpha0=%u%% aOth=%u%% maxA=%.3f alphaBox=(%u,%u)-(%u,%u) aCenter=(%u,%u)",
               (unsigned)sd.Width, (unsigned)sd.Height,
               (unsigned)(n_no * 100u / ftotal), (unsigned)(n_zero * 100u / ftotal),
               (unsigned)(n_pos * 100u / ftotal), (unsigned)(n_neg * 100u / ftotal),
               (unsigned)(n_max * 100u / ftotal), (float)best_speed, best_x, best_y,
               max_r, max_g, max_b,
               (unsigned)(n_a1 * 100u / ftotal), (unsigned)(n_a0 * 100u / ftotal),
               (unsigned)(n_a_other * 100u / ftotal), max_a,
               n_a1 ? a_min_x : 0u, n_a1 ? a_min_y : 0u,
               n_a1 ? a_max_x : 0u, n_a1 ? a_max_y : 0u,
               n_a1 ? (unsigned)(a_cx / n_a1) : 0u, n_a1 ? (unsigned)(a_cy / n_a1) : 0u);
      MotionReportLog(reshade::log::level::info, fbuf);
      if (g_weapon_motion_debug > 0.5f && g_phasee_enabled >= 0.5f) {
        for (uint32_t row = 0u; row < 8u; ++row) {
          char tile_line[512];
          int pos = snprintf(tile_line, sizeof(tile_line), "[DLAA] motionBufTiles: sampledFrame=%u row=%u cells=written/rejected/moving", sampled_frame, row);
          for (uint32_t col = 0u; col < 8u && pos > 0 && (size_t)pos < sizeof(tile_line); ++col) {
            pos += snprintf(tile_line + pos, sizeof(tile_line) - (size_t)pos, " %u/%u/%u",
                            tile_written[row][col], tile_rejected[row][col], tile_moving[row][col]);
          }
          MotionReportLog(reshade::log::level::info, tile_line);
        }
      }

      // ── Center crop detail (the per-character summary) ──
      uint64_t c_no = 0, c_zero = 0, c_pos = 0, c_neg = 0, c_max = 0;
      uint64_t c_a1 = 0, c_a0 = 0;
      double c_speed_sum = 0.0;
      uint64_t c_speed_n = 0;
      double c_best = 0.0;
      float c_min_e = 2.f, c_max_e = -1.f;
      float center_rgba[4] = {0.f, 0.f, 0.f, 0.f};
      const UINT c_left = (sd.Width - kDw) / 2u, c_top = (sd.Height - kDh) / 2u;
      for (UINT y = 0; y < kDh; ++y) {
        for (UINT x = 0; x < kDw; ++x) {
          float q[4];
          read_texel(c_left + x, c_top + y, q);
          if (x == kDw / 2u && y == kDh / 2u) {
            center_rgba[0] = q[0];
            center_rgba[1] = q[1];
            center_rgba[2] = q[2];
            center_rgba[3] = q[3];
          }
          if (q[3] >= 0.99f)
            c_a1++;
          else if (q[3] <= 0.01f)
            c_a0++;
          // FIX 1b: alpha validity gate (see compute) — only packer-written
          // (o2.w=1) pixels are per-object candidates.
          if (q[3] < 0.5f) {
            c_no++;
            continue;
          }
          const double code = std::round((double)q[0] * 256.0) * 65536.0 + std::round((double)q[1] * 256.0) * 256.0 + std::round((double)q[2] * 256.0);
          const double e = g_phasee_enabled >= 0.5f ? 0.0 : code / 16777216.0;
          if (e < c_min_e) c_min_e = (float)e;
          if (e > c_max_e) c_max_e = (float)e;
          double cdx = 0.0, cdy = 0.0;
          const double csp = decode_px(q, &cdx, &cdy);
          if (csp < -0.5) {
            if (csp < -1.5)
              c_max++;
            else
              c_no++;
            continue;
          }
          if (csp < 1.0) {
            c_zero++;
            continue;
          }  // truly sub-pixel (<1px)
          if (std::fabs(cdx) >= std::fabs(cdy)) {
            if (cdx >= 0.0)
              c_pos++;
            else
              c_neg++;
          } else {
            if (cdy >= 0.0)
              c_pos++;
            else
              c_neg++;
          }
          c_speed_sum += csp;
          c_speed_n++;
          if (csp > c_best) c_best = csp;
        }
      }
      // ── Mode 7 full-resolution scan (DLAAPhaseBVelDebug=7): every pixel, no
      // 4px sampling. The HSV shows RANDOM scattered yellow/purple spots on the
      // character at still that survive every downstream fix; the 4px readback
      // hides a handful of scattered large-delta pixels (they round to 0%).
      // A 1px scan counts EVERY non-zeroVel pixel and lists the largest decoded
      // deltas with locations — if a few scattered pixels hold large deltas, the
      // source is the VS encode / prev-bone content, not the compute. ──
      if (g_phaseb_vel_debug > 6.5f) {
        uint64_t f_no = 0, f_zero = 0, f_pos = 0, f_neg = 0, f_max = 0, f_a1 = 0;
        double f_best = 0.0; UINT f_bx = 0, f_by = 0;
        struct TopPx { double sp; UINT x, y; double dx, dy; };
        TopPx top[8] = {};
        for (UINT y = 0; y < sd.Height; ++y) {
          for (UINT x = 0; x < sd.Width; ++x) {
            float q[4]; read_texel(x, y, q);
            if (q[3] >= 0.99f) f_a1++;
            // FIX 1b: alpha validity gate (see compute).
            if (q[3] < 0.5f) { f_no++; continue; }
            double dx = 0.0, dy = 0.0;
            const double sp = decode_px(q, &dx, &dy);
            if (sp < -0.5) { if (sp < -1.5) f_max++; else f_no++; continue; }
            if (sp < 1.0) { f_zero++; continue; }   // truly sub-pixel (<1px)
            if (std::fabs(dx) >= std::fabs(dy)) { if (dx >= 0.0) f_pos++; else f_neg++; }
            else { if (dy >= 0.0) f_pos++; else f_neg++; }
            if (sp > f_best) { f_best = sp; f_bx = x; f_by = y; }
            for (int t = 0; t < 8; ++t) {
              if (sp > top[t].sp) {
                for (int u = 7; u > t; --u) top[u] = top[u - 1];
                top[t] = {sp, x, y, dx, dy};
                break;
              }
            }
          }
        }
        char fsbuf[512];
        int o = snprintf(fsbuf, sizeof(fsbuf),
                         "[DLAA] fullScan %ux%u no=%llu zero=%llu pos=%llu neg=%llu "
                         "max=%llu a1=%llu best=%.2fpx@(%u,%u) top:",
                         (unsigned)sd.Width, (unsigned)sd.Height,
                         (unsigned long long)f_no, (unsigned long long)f_zero,
                         (unsigned long long)f_pos, (unsigned long long)f_neg,
                         (unsigned long long)f_max, (unsigned long long)f_a1,
                         (float)f_best, f_bx, f_by);
        for (int t = 0; t < 8 && top[t].sp > 0.0; ++t) {
          o += snprintf(fsbuf + o, sizeof(fsbuf) - (size_t)o,
                        " (%u,%u)d=(%+.1f,%+.1f)%.1fpx",
                        top[t].x, top[t].y, (float)top[t].dx, (float)top[t].dy,
                        (float)top[t].sp);
        }
        MotionReportLog(reshade::log::level::info, fsbuf);
      }
      // ── Mode 7 velocity-buffer readback: the HSV view displays the VELOCITY
      // buffer (r16g16/r32g32), NOT the motion buffer. The motion buffer is
      // provably clean at still (pos=0 neg=0 max=0 above) and the camera path
      // is identity at a still camera, so the velocity buffer should be all
      // zeros — if it is NOT, this scan shows exactly what the HSV displays and
      // where it comes from. If it IS all zeros, the yellow/purple spots are a
      // DEBUG-VIEW/DISPLAY bug, not the velocity. ──
      if (g_phaseb_vel_debug > 6.5f && d->velocity_texture.handle) {
        auto* vel_src = reinterpret_cast<ID3D11Texture2D*>(d->velocity_texture.handle);
        D3D11_TEXTURE2D_DESC vtd = {};
        vel_src->GetDesc(&vtd);
        if (!d->vel_dump_staging) {
          D3D11_TEXTURE2D_DESC td = {};
          td.Width = vtd.Width; td.Height = vtd.Height; td.MipLevels = 1; td.ArraySize = 1;
          td.Format = vtd.Format;
          td.SampleDesc.Count = 1;
          td.Usage = D3D11_USAGE_STAGING;
          td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
          if (FAILED(nd->CreateTexture2D(&td, nullptr, &d->vel_dump_staging))) { /* skip */ }
        }
        if (d->vel_dump_staging) {
          cl->CopyResource(d->vel_dump_staging, vel_src);
          D3D11_MAPPED_SUBRESOURCE vm = {};
          if (SUCCEEDED(cl->Map(d->vel_dump_staging, 0, D3D11_MAP_READ, 0, &vm))) {
            const bool is16 = (vtd.Format == DXGI_FORMAT_R16G16_FLOAT);
            const bool is32 = (vtd.Format == DXGI_FORMAT_R32G32_FLOAT);
            uint64_t v_nz = 0, v_n = 0;
            double v_max = 0.0; UINT v_mx = 0, v_my = 0;
            struct VTop { double sp; UINT x, y; float dx, dy; };
            VTop vtop[6] = {};
            for (UINT y = 0; y < vtd.Height; ++y) {
              const uint8_t* row = static_cast<const uint8_t*>(vm.pData) + (size_t)y * vm.RowPitch;
              for (UINT x = 0; x < vtd.Width; ++x) {
                float vx = 0.f, vy = 0.f;
                if (is16) {
                  const uint16_t* p = reinterpret_cast<const uint16_t*>(row + (size_t)x * 4u);
                  vx = HalfToFloat(p[0]); vy = HalfToFloat(p[1]);
                } else if (is32) {
                  const float* p = reinterpret_cast<const float*>(row + (size_t)x * 8u);
                  vx = p[0]; vy = p[1];
                } else continue;
                v_n++;
                const double sp = std::sqrt((double)vx * vx + (double)vy * vy);
                if (sp > 0.01) {
                  v_nz++;
                  if (sp > v_max) { v_max = sp; v_mx = x; v_my = y; }
                  for (int t = 0; t < 6; ++t) {
                    if (sp > vtop[t].sp) {
                      for (int u = 5; u > t; --u) vtop[u] = vtop[u - 1];
                      vtop[t] = {sp, x, y, vx, vy};
                      break;
                    }
                  }
                }
              }
            }
            char vbuf[512];
            int vo = snprintf(vbuf, sizeof(vbuf),
                              "[DLAA] velScan %ux%u fmt=%d nz=%llu/%llu max=%.2fpx@(%u,%u) top:",
                              (unsigned)vtd.Width, (unsigned)vtd.Height,
                              (int)vtd.Format, (unsigned long long)v_nz,
                              (unsigned long long)v_n, (float)v_max, v_mx, v_my);
            for (int t = 0; t < 6 && vtop[t].sp > 0.01; ++t) {
              vo += snprintf(vbuf + vo, sizeof(vbuf) - (size_t)vo,
                             " (%u,%u)v=(%+.2f,%+.2f)%.1fpx",
                             vtop[t].x, vtop[t].y, vtop[t].dx, vtop[t].dy,
                             (float)vtop[t].sp);
            }
            cl->Unmap(d->vel_dump_staging, 0);
            MotionReportLog(reshade::log::level::info, vbuf);
          }
        }
      }
      cl->Unmap(d->motion_dump_staging, 0);
      const uint64_t ctotal = (uint64_t)kDw * kDh;
      char cbuf[300];
      snprintf(cbuf, sizeof(cbuf),
               "[DLAA] motionBuf: crop=%ux%u@(%u,%u) noData=%u%% zeroVel=%u%% pos=%u%% "
               "neg=%u%% clampMax=%u%% avgSpeed=%.2fpx maxSpeed=%.2fpx minE=%.3f maxE=%.3f "
               "center=(%.3f,%.3f,%.3f,%.3f) alpha1=%u%% alpha0=%u%%",
               kDw, kDh, c_left, c_top,
               (unsigned)(c_no * 100u / ctotal), (unsigned)(c_zero * 100u / ctotal),
               (unsigned)(c_pos * 100u / ctotal), (unsigned)(c_neg * 100u / ctotal),
               (unsigned)(c_max * 100u / ctotal),
               c_speed_n ? (float)(c_speed_sum / (double)c_speed_n) : 0.f, (float)c_best, c_min_e, c_max_e,
               center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3],
               (unsigned)(c_a1 * 100u / ctotal), (unsigned)(c_a0 * 100u / ctotal));
      MotionReportLog(reshade::log::level::info, cbuf);
      // ── Mode 6 self-decode: the center pixel's 24-bit code holds
      // Ix = curNDC.x, Iy = prevNDC.x (4095-scale). Log the decoded NDC values
      // directly so the cur-vs-prev diagnosis is unambiguous:
      //   Ix ~ 2048 (curNDC.x ~ 0)  -> the CUR skin is the on-screen position (healthy)
      //   Iy displaced from 2048    -> the PREV skin is displaced (stale/mixed)
      // and vice versa. ──
      if (g_phaseb_vel_debug > 5.5f && center_rgba[3] >= 0.99f) {
        const double c_code = std::round((double)center_rgba[0] * 256.0) * 65536.0 +
                              std::round((double)center_rgba[1] * 256.0) * 256.0 +
                              std::round((double)center_rgba[2] * 256.0);
        const double c_ix = std::floor(c_code / 4096.0);
        const double c_iy = c_code - c_ix * 4096.0;
        const double c_cur = (c_ix / 4095.0) * 2.0 - 1.0;
        const double c_prev = (c_iy / 4095.0) * 2.0 - 1.0;
        char cb6[160];
        snprintf(cb6, sizeof(cb6),
                 "[DLAA] mode6 center: curNDC.x=%+.4f prevNDC.x=%+.4f (Ix=%.0f Iy=%.0f)",
                 (float)c_cur, (float)c_prev, c_ix, c_iy);
        MotionReportLog(reshade::log::level::info, cb6);
      }
    }
    d->motion_dump_pending = false;
  }

  // Issue a fresh full-texture copy for the next tick.
  cl->CopySubresourceRegion(d->motion_dump_staging, 0, 0, 0, 0, src, 0, nullptr);
  d->motion_dump_pending = true;
}

// ── Phase D: frame-end prev-bone promotion ──
// Promote each recaptured per-instance snapshot slot to prev (swap cur/prev; an
// unchanged slot already holds identical bytes and is skipped), so the next
// frame's patched VS re-skins with the PREVIOUS frame's bones (the cur captured
// at draw time this frame). Called at present (after all draws of frame N).
// Gated by DLAAPerObjectMotion >= Per-Object (>= 0.5): BOTH per-object and
// prev-bone modes feed the patched VS from these snapshots — per-object mode
// previously bound the identity placeholder, which produced bind-pose garbage
// (prevNDC from a model-space vertex, no world transform) instead of true
// motion. Uses the native immediate context.
static void CapturePrevBones(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  if (shader_injection.dlaa_per_object_motion < 0.5f) return;  // per-object motion off
  if (d->prev_bone_snaps.empty()) return;
  if (!cmd_list->get_native()) return;  // no native context: nothing to promote, as before
  for (auto& [key, snap] : d->prev_bone_snaps) {
    // OPT 1: an undrawn snap's cur is byte-identical to its last capture, so
    // copying it to prev is a no-op — skip the copy and keep prev_capture_frame
    // unchanged (the staleness guard sees the exact same age as today).
    // The "drawn this present cycle" signal is the flag set at the actual
    // draw-time capture (NOT a frame counter: d->frame_index advances inside
    // RunDLAA before present, so a counter comparison always fails here).
    if (g_opt_promote_drawn_only >= 0.5f && !snap.drawn_since_last_present) continue;
    for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
      // A slot whose capture metadata is unchanged was not recaptured since the
      // last promote, so cur and prev already hold the same bytes: nothing to do.
      const auto& slot_meta = snap.slot_meta[s];
      const auto& prev_meta = snap.prev_meta[s];
      if (slot_meta.owner == prev_meta.owner && slot_meta.bone == prev_meta.bone &&
          slot_meta.frame == prev_meta.frame && slot_meta.seq == prev_meta.seq &&
          slot_meta.serial == prev_meta.serial)
        continue;
      std::swap(snap.cur_buffer[s], snap.prev_buffer[s]);
      std::swap(snap.cur_srv[s], snap.prev_srv[s]);
      snap.prev_meta[s] = slot_meta;
    }
    snap.prev_capture_frame = snap.last_draw_frame;  // prev now holds the cur captured at this frame
    snap.drawn_since_last_present = false;
    snap.rr = 0u;
  }
  d->bone_group_index_dirty = true;  // prev_meta promotion changed qualification inputs
}

// ── Phase W present-time promotion: copy each registered rigid World snapshot's
// cur into its prev twin so the next frame's patched VS transforms with the
// PREVIOUS frame's World matrix. Mirrors CapturePrevBones.
static void CapturePrevWorlds(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  if (shader_injection.dlaa_per_object_motion < 0.5f) return;  // per-object motion off
  if (d->prev_world_snaps.empty()) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!ctx) return;
  for (auto& [key, snap] : d->prev_world_snaps) {
    (void)key;
    if (g_opt_promote_drawn_only >= 0.5f && !snap.drawn_since_last_present) continue;
    for (uint32_t s = 0u; s < DeviceData::kRigidPrevWorldSlots; ++s)
      if (snap.prev_buffer[s] && snap.cur_buffer[s])
        ctx->CopyResource(snap.prev_buffer[s], snap.cur_buffer[s]);
    snap.prev_capture_frame = snap.last_draw_frame;
    snap.drawn_since_last_present = false;
    snap.prev_draws = snap.rr;
    snap.rr = 0u;
  }
}

// ── Phase B frame-burst per-object delta dump (DLAAPhaseBVelFrameDump) ──
// The 1/sec motionBuf readback CLASSIFIES the delta into bands, and the zeroVel
// band (E in [0.49,0.51], |delta| up to several px at S=2) HIDES an oscillating
// per-object delta — so "static looks clean" in the readback while the HSV view
// (scale 50 -> any |delta| >= 0.02px at full brightness) shows the character
// covered in rapidly-changing colors. This burst instead decodes the ACTUAL
// delta (px) at the alpha-box CENTER (the character) EVERY frame for N frames:
//   - static, smooth small sine (~0.1-2px, correlated with the idle cycle)
//     => REAL idle/animation motion poisoning DLSS (fix: stabilize it)
//   - static, alternating 0 / large or random garbage
//     => the prev snapshot is stale/wrong (fix: the capture, not the compute)
//   - moving: clean walk delta (magnitude/direction follow the walk) vs wrong
// Run: set DLAAPhaseBVelFrameDump = 90 (or 120), stand still ~2s then walk ~2s,
// then paste the [DLAA] burst lines. Auto-resets the setting to 0 when done.
static void MaybeLogMotionFrameBurst(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  auto* src = ResolveMotionSourceTexture(d);
  if (!src) return;
  if (shader_injection.dlaa_per_object_motion < 0.5f) return;
  // Expire the context-capture window once the armed frames have passed.
  if (d->diag_ctx_until != 0u && d->frame_index > d->diag_ctx_until)
    d->diag_ctx_until = 0u;
  auto* dev = cmd_list->get_device();
  auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
  if (!dev || !cl || !nd) return;
  // DLAAPhaseBCharMotionDebug (the master diagnostic toggle) also runs ONE
  // velocity burst when switched on, so the final-MV classification is always
  // captured without setting DLAAPhaseBVelFrameDump separately. An explicit
  // DLAAPhaseBVelFrameDump still wins when both are set (it re-arms here).
  const bool cd_on = g_char_motion_debug > 0.5f;
  if (cd_on && !d->char_debug_prev_on) d->motion_burst_auto_armed = true;
  d->char_debug_prev_on = cd_on;
  if (g_phaseb_vel_frame_dump <= 0.5f && cd_on && d->motion_burst_auto_armed &&
      d->motion_burst_remaining == 0u) {
    d->motion_burst_remaining = (uint32_t)std::clamp(g_phaseb_burst_frames, 1.0f, 600.0f);
    d->motion_burst_auto_armed = false;
    char armbuf[96];
    snprintf(armbuf, sizeof(armbuf), "[DLAA] burst auto-armed: %u frames",
             (unsigned)d->motion_burst_remaining);
    MotionReportLog(reshade::log::level::info, armbuf);
  }
  if (g_phaseb_vel_frame_dump > 0.5f && d->motion_burst_remaining == 0u) {
    d->motion_burst_remaining = (uint32_t)std::clamp(g_phaseb_vel_frame_dump, 1.0f, 300.0f);
  }
  if (d->motion_burst_remaining == 0u) return;

  D3D11_TEXTURE2D_DESC sd = {};
  src->GetDesc(&sd);
  if (d->motion_burst_staging) {
    D3D11_TEXTURE2D_DESC sd2 = {};
    d->motion_burst_staging->GetDesc(&sd2);
    if (sd2.Width != sd.Width || sd2.Height != sd.Height || sd2.Format != sd.Format) {
      d->motion_burst_staging->Release();
      d->motion_burst_staging = nullptr;
    }
  }
  if (!d->motion_burst_staging) {
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = sd.Width; td.Height = sd.Height; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = sd.Format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(nd->CreateTexture2D(&td, nullptr, &d->motion_burst_staging))) return;
  }
  cl->CopySubresourceRegion(d->motion_burst_staging, 0, 0, 0, 0, src, 0, nullptr);
  D3D11_MAPPED_SUBRESOURCE m = {};
  if (FAILED(cl->Map(d->motion_burst_staging, 0, D3D11_MAP_READ, 0, &m))) return;
  const uint8_t* p = static_cast<const uint8_t*>(m.pData);
  const double wp = (double)sd.Width * 0.5, hp = (double)sd.Height * 0.5;
  // The dedicated carrier is raw VS output. In Full-MV + Global-jitter mode it
  // still contains -J_current; the velocity compute removes that term before
  // producing DLSS MVs. Mirror that correction here so the burst reports the
  // value that actually reaches the final velocity buffer, while retaining the
  // raw value at the center for auditability.
  const bool correct_global_carrier =
      g_phasee_enabled >= 0.5f && g_phaseb_vel_full_mv >= 0.5f;
  const double carrier_jitter_x = (double)d->jitter_x * wp;
  const double carrier_jitter_y = -(double)d->jitter_y * hp;
  // FIX 1c (encode re-center): delta = E - 0.75 (S=1 both modes).
  uint64_t n_a1 = 0, a_cx = 0, a_cy = 0;
  UINT a_min_x = sd.Width, a_min_y = sd.Height, a_max_x = 0u, a_max_y = 0u;
  double max_speed = 0.0;
  UINT max_x = 0u, max_y = 0u;
  double max_vx = 0.0, max_vy = 0.0;
  uint32_t n_over20 = 0u, n_over50 = 0u, n_over100 = 0u;
  struct BurstTopPx { double sp, vx, vy; UINT x, y; };
  BurstTopPx top[3] = {};
  constexpr UINT sx = 2u, sy = 2u;
  auto read_texel = [&](UINT x, UINT y, float out[4]) {
    if (sd.Format == DXGI_FORMAT_R32G32B32A32_FLOAT) {
      const float* q = reinterpret_cast<const float*>(p + (size_t)y * m.RowPitch) + (size_t)x * 4u;
      out[0] = q[0]; out[1] = q[1]; out[2] = q[2]; out[3] = q[3];
    } else {
      const uint8_t* q = p + (size_t)y * m.RowPitch + (size_t)x * 4u;
      out[0] = q[0] / 255.f; out[1] = q[1] / 255.f; out[2] = q[2] / 255.f; out[3] = q[3] / 255.f;
    }
  };
  for (UINT y = 0; y < sd.Height; y += sy) {
    for (UINT x = 0; x < sd.Width; x += sx) {
      float q[4]; read_texel(x, y, q);
      if (q[3] < 0.99f) continue;
      n_a1++;
      if (x < a_min_x) a_min_x = x;
      if (x > a_max_x) a_max_x = x;
      if (y < a_min_y) a_min_y = y;
      if (y > a_max_y) a_max_y = y;
      a_cx += x; a_cy += y;
      double dx = 0.0, dy = 0.0;
      if (g_phasee_enabled >= 0.5f) {
        dx = (double)q[0] * wp;
        dy = -(double)q[1] * hp;
        if (correct_global_carrier) {
          dx += carrier_jitter_x;
          dy += carrier_jitter_y;
        }
      } else {
        const double code = std::round((double)q[0] * 256.0) * 65536.0 +
                            std::round((double)q[1] * 256.0) * 256.0 +
                            std::round((double)q[2] * 256.0);
        if (code <= 0.5) continue;
        const double ix = std::floor(code / 4096.0);
        const double iy = code - ix * 4096.0;
        dx = ((ix / 4096.0) - 0.75) * wp;
        dy = -((iy / 4096.0) - 0.75) * hp;
      }
      const double sp = std::sqrt(dx * dx + dy * dy);
      if (sp > max_speed) {
        max_speed = sp;
        max_x = x; max_y = y; max_vx = dx; max_vy = dy;
      }
      if (sp > 20.0) n_over20++;
      if (sp > 50.0) n_over50++;
      if (sp > 100.0) n_over100++;
      if (sp > top[2].sp) {
        top[2] = {sp, dx, dy, x, y};
        for (int i = 2; i > 0 && top[i].sp > top[i - 1].sp; --i) {
          const BurstTopPx t = top[i]; top[i] = top[i - 1]; top[i - 1] = t;
        }
      }
    }
  }
  char buf[400];
  if (n_a1) {
    const UINT cx = (UINT)(a_cx / n_a1), cy = (UINT)(a_cy / n_a1);
    float cq[4]; read_texel(cx, cy, cq);
    double raw_dx = 0.0, raw_dy = 0.0;
    double dx = 0.0, dy = 0.0;
    if (g_phasee_enabled >= 0.5f && cq[3] >= 0.5f) {
      raw_dx = (double)cq[0] * wp;
      raw_dy = -(double)cq[1] * hp;
      dx = raw_dx;
      dy = raw_dy;
      if (correct_global_carrier) {
        dx += carrier_jitter_x;
        dy += carrier_jitter_y;
      }
    } else {
      const double code = std::round((double)cq[0] * 256.0) * 65536.0 +
                          std::round((double)cq[1] * 256.0) * 256.0 +
                          std::round((double)cq[2] * 256.0);
      if (code > 0.5) {
      const double ix = std::floor(code / 4096.0);
      const double iy = code - ix * 4096.0;
      const double vx = (ix / 4096.0) - 0.75;
      const double vy = (iy / 4096.0) - 0.75;
      dx = vx * wp; dy = -vy * hp;
      }
    }
    snprintf(buf, sizeof(buf),
             "[DLAA] burst f=%llu c=(%u,%u) raw=(%+.2f,%+.2f) d=(%+.2f,%+.2f)px |d|=%.2f maxD=%.2fpx "
             "@(%u,%u) v=(%+.2f,%+.2f) n20=%u n50=%u n100=%u box=%ux%u a1=%llu",
             (unsigned long long)d->frame_index, cx, cy, (float)raw_dx, (float)raw_dy,
             (float)dx, (float)dy,
             (float)std::sqrt(dx * dx + dy * dy), (float)max_speed,
             max_x, max_y, (float)max_vx, (float)max_vy,
             (unsigned)n_over20, (unsigned)n_over50, (unsigned)n_over100,
             (unsigned)(a_max_x - a_min_x), (unsigned)(a_max_y - a_min_y),
             (unsigned long long)n_a1);
  } else {
    snprintf(buf, sizeof(buf), "[DLAA] burst f=%llu NO alpha pixels",
             (unsigned long long)d->frame_index);
  }
  cl->Unmap(d->motion_burst_staging, 0);
  MotionReportLog(reshade::log::level::info, buf);
  // ── Frame-burst context capture: a maxD spike (wrong MV region) arms
  // unthrottled per-draw Phase B diag for the next frames so the log names
  // WHICH draw/key wrote the wrong pixels. The event repeats on consecutive
  // frames, so the armed window catches the producing draw. ──
  if (max_speed > 20.0) {
    if (d->diag_ctx_until == 0u || d->frame_index > d->diag_ctx_until) {
      d->diag_ctx_until = d->frame_index + 1u;
      char ctxbuf[128];
      snprintf(ctxbuf, sizeof(ctxbuf),
               "[DLAA] burst-ctx: armed full draw context through f=%llu (maxD=%.2fpx)",
               (unsigned long long)d->diag_ctx_until, (float)max_speed);
      MotionReportLog(reshade::log::level::info, ctxbuf);
    }
    if (n_a1 && top[0].sp > 0.0) {
      char topbuf[400];
      snprintf(topbuf, sizeof(topbuf),
               "[DLAA] burst top3 f=%llu: (%u,%u|%+.2f,%+.2f|%.1f) (%u,%u|%+.2f,%+.2f|%.1f) (%u,%u|%+.2f,%+.2f|%.1f)",
               (unsigned long long)d->frame_index,
               top[0].x, top[0].y, (float)top[0].vx, (float)top[0].vy, (float)top[0].sp,
               top[1].x, top[1].y, (float)top[1].vx, (float)top[1].vy, (float)top[1].sp,
               top[2].x, top[2].y, (float)top[2].vx, (float)top[2].vy, (float)top[2].sp);
      MotionReportLog(reshade::log::level::info, topbuf);
    }
  }
  d->motion_burst_remaining--;
  if (d->motion_burst_remaining == 0u) g_phaseb_vel_frame_dump = 0.f;
}

// ── Phase B bone-topology summary (diagnostic) ──
// Logs (throttled to ~every 2s) how the game owns its bone buffers: how many
// distinct bones/keys, which bones are shared by >1 key (same-mesh/instance
// collisions), which keys rotate through >1 bone handle (ring buffers), and the
// freshest/oldest prev-capture age seen. This decides the snapshot key policy.
static void LogBoneTopology(DeviceData* d) {
  if (!d || d->prev_bone_snaps.empty()) return;
  if (d->frame_index - d->diag_topology_log_frame < 120u) return;
  d->diag_topology_log_frame = d->frame_index;
  uint32_t shared_bones = 0u, ring_keys = 0u;
  std::string shared, ring;
  char tmp[96];
  for (auto& [bh, keys] : d->diag_bone_keys) {
    if (keys.size() <= 1u) continue;
    if (shared_bones) shared += ",";
    sprintf_s(tmp, "0x%llX:%u", (unsigned long long)bh, (unsigned)keys.size());
    shared += tmp;
    shared_bones++;
  }
  for (auto& [k, bones] : d->diag_key_bones) {
    if (bones.size() <= 1u) continue;
    if (ring_keys) ring += ",";
    sprintf_s(tmp, "0x%llX:%u", (unsigned long long)k, (unsigned)bones.size());
    ring += tmp;
    ring_keys++;
  }
  // Prev-capture freshness: how old (in frames) is the bones content the last
  // bound prev held. Age 1 = perfect; >>1 = ring/stale.
  uint64_t min_age = UINT64_MAX, max_age = 0u;
  for (auto& [key, snap] : d->prev_bone_snaps) {
    if (!snap.prev_capture_frame) continue;
    uint64_t age = d->frame_index - snap.prev_capture_frame;
    if (age < min_age) min_age = age;
    if (age > max_age) max_age = age;
  }
  // Per-VS prevBones/identity bind counts (real/identity per vs hash).
  std::string bindsum;
  for (auto& [vh, cnt] : d->diag_bind_counts) {
    char tmp[96];
    sprintf_s(tmp, "0x%08X:%llu/%llu", vh, (unsigned long long)cnt[0],
              (unsigned long long)cnt[1]);
    if (!bindsum.empty()) bindsum += ",";
    bindsum += tmp;
  }
  d->diag_bind_counts.clear();
  std::string msg = "[DLAA] boneTopology: bones=" + std::to_string(d->diag_bone_keys.size()) +
                    " keys=" + std::to_string(d->prev_bone_snaps.size()) +
                    " sharedBones=" + std::to_string(shared_bones) + "{" + shared + "}" +
                    " ringKeys=" + std::to_string(ring_keys) + "{" + ring + "}" +
                    " prevAge=" + (min_age == UINT64_MAX ? std::string("n/a") : std::to_string(min_age)) +
                    ".." + (max_age == 0u ? std::string("n/a") : std::to_string(max_age)) +
                    " bindReal/identity={" + bindsum + "}";
  MotionReportLog(reshade::log::level::info, msg.c_str());
}

// ── Diag: dump the first 4x4 matrix of a structured bone buffer via a staging
// copy (throttled by the caller). Confirms the game's bone buffer and our prev
// snapshot hold real affine matrices — if the prev snapshot is identity/zero,
// the injected prev-bone skin yields a degenerate clip -> prevNDC NaN -> E=0. ──
static uint64_t g_bone_dump_last = 0;
static uint64_t g_cb_diag_last = 0;
static void DumpBoneFirstMat(ID3D11Device* nd, ID3D11DeviceContext* ctx,
                             ID3D11Buffer* buf, const char* tag) {
  if (!nd || !ctx || !buf) return;
  D3D11_BUFFER_DESC bd = {};
  buf->GetDesc(&bd);
  if (bd.ByteWidth < 64u) return;
  D3D11_BUFFER_DESC sd = {};
  sd.ByteWidth = 64u;  // one 4x4 matrix
  sd.Usage = D3D11_USAGE_STAGING;
  sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Buffer* staging = nullptr;
  if (FAILED(nd->CreateBuffer(&sd, nullptr, &staging))) return;
  D3D11_BOX box = {0, 0, 0, 64u, 1, 1};
  ctx->CopySubresourceRegion(staging, 0, 0, 0, 0, buf, 0, &box);
  D3D11_MAPPED_SUBRESOURCE m = {};
  if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) {
    const float* f = static_cast<const float*>(m.pData);
    char line[340];
    snprintf(line, sizeof(line),
             "[DLAA] bone[%s]: %+.4f %+.4f %+.4f %+.4f | %+.4f %+.4f %+.4f %+.4f | "
             "%+.4f %+.4f %+.4f %+.4f | %+.4f %+.4f %+.4f %+.4f",
             tag, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7],
             f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
    MotionReportLog(reshade::log::level::info, line);
    ctx->Unmap(staging, 0);
  }
  staging->Release();
}

// (Crash-window trace now lives in MaybeTraceCrashWindow below the draw hooks.)
// Forward decl: evidence dump folder resolver (defined with the dump helpers).
static const std::string& GetPhasebDir();
static const std::string& GetPhasewDir();

// Draw-time binding for patched skinned VSs: bind the CURRENT bone buffer to
// the patched VS's prev-bone t# slot and the addon's prevVP cbuffer to its b#
// slot. B.4 smoke test uses t# = CURRENT bones (identity prev, reproduces the
// old current-pose motion); Phase D replaces it with true per-bone-buffer
// prev twins. Uses the native context (bind_shader_resource_views is not in
// the public command_list API).
// Crash-window trace, INDEPENDENT of the per-object-motion toggle (the crash
// reproduces with it off too, so the trace must not be gated by it). Runs for
// every draw whose current VS is a patched one, when evidence capture is on.
// Crash capture: record every draw into an in-memory ring buffer (bounded so
// memory stays flat). The ring is dumped to drawtrace.log exactly when the GPU
// device dies. GPU execution is asynchronous, so these draws are leads rather
// than proof of which command failed. Weapon Logs also enables the bounded ring.
static void MaybeTraceCrashWindow(reshade::api::command_list* cmd_list, DeviceData* d) {
  if ((g_phaseb_dump < 0.5f && g_weapon_motion_debug < 0.5f) || cmd_list == nullptr || d == nullptr) return;
  const uint32_t vh = CurrentVsHash(cmd_list, d);
  const uint32_t ph = CurrentPsHash(cmd_list, d);
  const auto it = d->patched_vs_by_hash.find(vh);
  const bool patched = it != d->patched_vs_by_hash.end();
  std::array<char, 256> line = {};
  snprintf(line.data(), line.size(), "f=%u vs=0x%08X ps=0x%08X rtvs=%u patched=%d rigid=%d item=%d emits=%d psCandidate=%d motionAvailable=%d",
           d->frame_index, vh, ph, d->last_rtv_count, static_cast<int>(patched),
           static_cast<int>(patched && it->second.is_rigid), static_cast<int>(patched && it->second.is_rigid_item),
           static_cast<int>(patched && it->second.emits_velocity), static_cast<int>(d->phasee_ps_candidates.contains(ph)),
           static_cast<int>(d->motion_rtv.handle != 0u));
  d->crash_ring.emplace_back(line.data());
  const size_t trace_limit = (g_weapon_motion_debug > 0.5f ? 32768u : 2048u);
  while (d->crash_ring.size() > trace_limit) {
    d->crash_ring.pop_front();
  }
  // The explicit Phase B dump also writes an uncapped list of patched draws.
  if (patched && g_phaseb_dump >= 0.5f) {
    char ppath[1024];
    snprintf(ppath, sizeof(ppath), "%s/patched.log", GetPhasebDir().c_str());
    FILE* pf = nullptr;
    fopen_s(&pf, ppath, "a");
    if (pf) {
      fprintf(pf, "f=%u vs=0x%08X ps=0x%08X rtvs=%u%s\n", d->frame_index, vh, ph,
              d->last_rtv_count, d->motion_rtv.handle ? " motionRTV=1" : "");
      fclose(pf);
    }
  }
}

// Item dump log: append each rigid-item (books/torches) draw to phasew/item.log
// (the item-scoped analog of phaseb/patched.log). Gated on DLAAPhaseWItemDump;
// independent of the Phase W toggles (it logs only what IS patched as an item).
// Duplicate throttle: identical CONSECUTIVE (vs,ps,rtvs,motionRTV) signatures are
// NOT re-appended; they are counted and summarized once the signature changes, so
// item.log stays short enough to parse (it was >10k mostly-duplicate lines).
static void MaybeLogItemDraw(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (g_phase_item_dump < 0.5f || !cmd_list || !d) return;
  uint32_t vh = CurrentVsHash(cmd_list, d);
  const auto it = d->patched_vs_by_hash.find(vh);
  if (it == d->patched_vs_by_hash.end() || !it->second.is_rigid_item) return;
  uint32_t ph = CurrentPsHash(cmd_list, d);
  char sig[160];
  snprintf(sig, sizeof(sig), "vs=0x%08X ps=0x%08X rtvs=%u%s",
           vh, ph, d->last_rtv_count, d->motion_rtv.handle ? " motionRTV=1" : "");
  if (d->item_log_last_sig[0] != '\0' && strcmp(sig, d->item_log_last_sig) == 0) {
    ++d->item_log_dup_count;
    return;
  }
  char ipath[1024];
  snprintf(ipath, sizeof(ipath), "%s/item.log", GetPhasewDir().c_str());
  FILE* ipf = nullptr;
  fopen_s(&ipf, ipath, "a");
  if (ipf) {
    if (d->item_log_dup_count > 0u) {
      fprintf(ipf, "  ... (skipped %u identical item draws)\n", d->item_log_dup_count);
    }
    fprintf(ipf, "f=%u %s\n", d->frame_index, sig);
    fclose(ipf);
  }
  strncpy_s(d->item_log_last_sig, sig, _TRUNCATE);
  d->item_log_last_sig[sizeof(d->item_log_last_sig) - 1u] = '\0';
  d->item_log_dup_count = 0u;
}

// Dump the crash ring to drawtrace.log (once per device lifetime). Called when
// the GPU is detected dead (velocity pipeline creation fails) or at present
// failure. Overwrites the file so each run's capture is clean.
static void FlushCrashRing(DeviceData* d) {
  if (!d || d->crash_ring_dumped || d->crash_ring.empty()) return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/drawtrace.log", GetPhasebDir().c_str());
  FILE* f = nullptr;
  fopen_s(&f, path, "w");
  if (f != nullptr) {
    bool written = true;
    for (const auto& line : d->crash_ring) {
      if (fputs(line.c_str(), f) == EOF || fputc('\n', f) == EOF) {
        written = false;
        break;
      }
    }
    if (fclose(f) != 0) {
      written = false;
    }
    if (written) {
      d->crash_ring_dumped = true;
      std::array<char, 1200> message = {};
      snprintf(message.data(), message.size(), "[DLAA] rigid crash-trace path=%s entries=%zu", path, d->crash_ring.size());
      MotionReportLog(reshade::log::level::warning, message.data());
      d->crash_ring.clear();
    } else {
      LogThrottled("crash-trace-write-failed", reshade::log::level::warning, 1u, 0u,
                   "[DLAA] rigid crash-trace result=write-failed path=%s", path);
    }
  } else {
    LogThrottled("crash-trace-open-failed", reshade::log::level::warning, 1u, 0u,
                 "[DLAA] rigid crash-trace result=open-failed path=%s", path);
  }
}

// Restore the game's original VS t#/b# bindings that MaybeBindPatchedVs
// overwrote on the previous patched draw. Without this, the patched VS's extra
// structured-bone SRV stays bound and a LATER draw whose VS reads that slot as
// a Texture2D faults the GPU (TDR) — the post-FXAA crash signature. Only
// restores if our placeholder is still bound at the slot (the game may have
// rebound it for its own use, in which case the leak is already gone). Must run
// BEFORE MaybeBindPatchedVs in the draw hook.
static void MaybeRestorePatchedBinds(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!d || !d->patched_bind_restore_pending) return;
  ScopedCpuTimer cpu_site(kCpuRestoreBinds);
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!ctx) return;
  ID3D11Buffer* rb_b = nullptr;
  ctx->VSGetConstantBuffers(d->prev_vp_slot, 1u, &rb_b);
  const bool b_is_ours = (rb_b == d->prev_vp_cb);
  if (b_is_ours) {
    ID3D11Buffer* cb = d->prev_vp_saved_cb;
    ctx->VSSetConstantBuffers(d->prev_vp_slot, 1u, &cb);
  }
  if (rb_b) rb_b->Release();
  for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
    ID3D11ShaderResourceView* rb_t = nullptr;
    ctx->VSGetShaderResources(d->prev_bone_slot + s, 1u, &rb_t);
    const bool t_is_ours = (rb_t == d->prev_bones_srv) || (rb_t == d->last_bound_bone_srv[s]);
    if (t_is_ours) {
      ID3D11ShaderResourceView* sv = d->prev_bone_saved_srv[s];
      ctx->VSSetShaderResources(d->prev_bone_slot + s, 1u, &sv);
    }
    if (rb_t) rb_t->Release();
    if (d->prev_bone_saved_srv[s]) { d->prev_bone_saved_srv[s]->Release(); d->prev_bone_saved_srv[s] = nullptr; }
    d->last_bound_bone_srv[s] = nullptr;
  }
  if (d->prev_vp_saved_cb) { d->prev_vp_saved_cb->Release(); d->prev_vp_saved_cb = nullptr; }
  d->prev_bone_slot = 0u;
  d->prev_vp_slot = 0u;
  d->bound_real_prev_bones = false;
  // Restore the RIGID path's prev-World cbuffer slots (bound by MaybeBindPatchedRigidVs).
  if (d->prev_world_slot != 0u) {
    for (uint32_t s = 0u; s < DeviceData::kRigidPrevWorldSlots; ++s) {
      ID3D11Buffer* rb_w = nullptr;
      ctx->VSGetConstantBuffers(d->prev_world_slot + s, 1u, &rb_w);
      const bool w_is_ours = (rb_w == d->last_bound_world_cb[s]);
      if (w_is_ours) {
        ID3D11Buffer* cb = d->prev_world_saved_cb[s];
        ctx->VSSetConstantBuffers(d->prev_world_slot + s, 1u, &cb);
      }
      if (rb_w) rb_w->Release();
      if (d->prev_world_saved_cb[s]) { d->prev_world_saved_cb[s]->Release(); d->prev_world_saved_cb[s] = nullptr; }
      d->last_bound_world_cb[s] = nullptr;
    }
    d->prev_world_slot = 0u;
  }
  d->patched_bind_restore_pending = false;
}

// Draw-time binding for patched skinned VSs: bind the addon-owned placeholder
// prev-bone buffer to the patched VS's prev-bone t# slot and the addon's
// prevVP cbuffer to its b# slot. UNCONDITIONAL (not gated by the per-object-
// motion toggle): the generic
// patcher compiles the prev-bone/prevVP reads into EVERY skinned VS, so the VS
// must always be fed valid resources — reading an unbound/stale t1 or b1 at
// draw time is a GPU fault (TDR). prev_vp_cb used to be created lazily at
// present, so frame 0's first character draw had an UNBOUND b1 (this crashed
// in BOTH toggle modes). The toggle only controls whether the motion data is
// USED (MaybeAppendMotionRtvStrict + the velocity compute), not whether the VS gets
// its inputs. B.4 smoke test uses t# = an addon-owned identity placeholder
// (safe always-bind, no dependency on the game's slot-0 SRV); Phase D
// replaces it with true per-bone-buffer prev twins. Uses the native context
// (bind_shader_resource_views is not in the public command_list API).
static void MaybeBindPatchedVs(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  uint32_t vh = CurrentVsHash(cmd_list, d);
  auto it = d->patched_vs_by_hash.find(vh);
  if (it == d->patched_vs_by_hash.end()) return;
  if (it->second.is_rigid) return;  // rigid (weapon) VSs are handled by MaybeBindPatchedRigidVs
  ScopedCpuTimer cpu_site(kCpuBindPatchedVs);
  // Ensure the prevVP cbuffer exists BEFORE binding (frame 0's first draw
  // happens before the first present, which was the old lazy-creation point).
  if (!d->prev_vp_cb) EnsurePrevVpCb(cmd_list->get_device(), d);
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!ctx) return;
  // Prev-bone SRV at t#: ALWAYS bind the addon-owned stride-64 structured
  // placeholder (identity). Phase D (Per-Object Motion = Prev-Bone) replaces it
  // with the PREVIOUS-frame twin of the game's CURRENT bone buffer, so the
  // patched VS re-skins with last frame's bones -> real limb motion. We bind OUR
  // buffer — never the game's slot-0 VS SRV directly — for some passes slot 0 is
  // not a bone buffer (e.g. a texture), and feeding a texture to the patched
  // VS's ld_structured t#,64 is a descriptor-kind mismatch that TDRs the GPU.
  if (!EnsurePrevBonesSrv(cmd_list->get_device(), d)) return;
  // Set when a real per-instance snapshot was captured this draw. Determines
  // whether the K prev-bone slots get the real prev SRVs (snapshot present) or
  // the identity placeholder (never leave a patched skinned VS slot unbound).
  DeviceData::PrevBoneSnap* bound_snap = nullptr;
  int snap_miss_reason = 0;
  int own_sel_slot = -1;
  int own_reason_code = 4;
  d->skinned_po_motion_valid = true;
  if (shader_injection.dlaa_per_object_motion >= 0.5f &&
      (g_opt_bind_capture_only < 0.5f ||
       d->phasee_ps_candidates.contains(CurrentPsHash(cmd_list, d)))) {
    // OPT 2: when DLAAOptBindCaptureOnly is on, the per-instance prev-bone
    // capture runs only on draws whose PS actually consumes the velocity encode
    // (the velocity-compatible G-buffer packer set — the same gate
    // MaybeAppendMotionRtvStrict uses). Depth/outline/low-res patched draws bind the
    // identity placeholder instead (their encode is dropped), saving the key
    // COM queries + a full-bone-buffer CopyResource on every patched draw.
    // Draw-time per-INSTANCE prev-bone capture. At this point the game has JUST
    // bound THIS frame's bone buffer at bone_game_slot (usually t0) — that
    // buffer holds frame N's bones RIGHT NOW. We CopyResource it into this
    // instance's "cur" snapshot and bind the instance's "prev" (promoted from
    // cur at present) so the patched VS re-skins with frame N-1's bones.
    //
    // Gated at >= Per-Object (0.5), NOT just Prev-Bone (1.5): the per-object
    // velocity encode also needs the PREVIOUS frame's position. Binding the
    // identity placeholder there (the old <1.5 behavior) made prevNDC =
    // prevVP x bind-pose MODEL-space vertex (this engine's bones bake the
    // world transform, so an identity re-skin is not even in world space) —
    // garbage deltas that only look plausible as bind-pose parallax on some
    // camera angles. Both modes now re-skin with the true previous pose.
    // Key = (b0 cbuffer + VB slot0 + BONE-buffer handle). The VS hash is NOT
    // usable (a VS is SHARED across many characters — eyeballs/skin/clothing —
    // so a shader key would mix their bones). b0 is the SHARED scene cbuffer in
    // this engine and VB0 is shared by same-mesh characters, so the bone handle
    // (folded into the key below once confirmed stride-64 structured) is the
    // real per-character discriminator — without it every same-mesh character
    // collided on ONE snapshot and mixed bones. If the game rotates a ring of
    // bone buffers for a character, each ring slot gets its own snapshot (prev
    // is ring-period stale but never mixed across characters). Only ever bind
    // our own snapshot SRV (never the game's SRV itself) so the ld_structured
    // descriptor kind is always valid.
    ScopedCpuTimer cpu_query(kCpuBvsQuery);
    ID3D11Buffer* b0 = nullptr;
    ctx->VSGetConstantBuffers(0u, 1u, &b0);
    ID3D11Buffer* vb0 = nullptr;
    UINT vb_stride = 0u, vb_offset = 0u;
    ctx->IAGetVertexBuffers(0u, 1u, &vb0, &vb_stride, &vb_offset);
    if (b0 && vb0) {
      // Boost-style hash_combine: heap pointers' entropy is mostly in the low
      // bits, so a naive (b0<<32)^vb0 would collide; this mixes both fully.
      const uint64_t b0k = (uint64_t)(uintptr_t)b0;
      const uint64_t vbk = (uint64_t)(uintptr_t)vb0;
      // Per-mesh identity = (cb0 + VB0). cb0 is the SHARED scene/globals
      // cbuffer (the patched VS reads ViewProjection at cb0[10..13] from it)
      // and VB0 is shared by every same-mesh instance, so neither alone
      // discriminates a mesh; the bone-buffer handle (folded into the key below
      // once confirmed stride-64 structured) is the per-instance discriminator.
      // The key itself is built further down with a proper 64-bit mix.
      ID3D11ShaderResourceView* game_srv = nullptr;
      ctx->VSGetShaderResources(it->second.bone_game_slot, 1u, &game_srv);
      if (game_srv) {
        ID3D11Resource* res = nullptr;
        game_srv->GetResource(&res);
        if (res) {
          D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
          res->GetType(&dim);
          if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
            auto* gb = static_cast<ID3D11Buffer*>(res);
            D3D11_BUFFER_DESC gd = {};
            gb->GetDesc(&gd);
            if ((gd.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) && gd.StructureByteStride == 64u) {
              // Fold the bone-buffer handle into the key. Without it, every
              // character sharing (cb0,VB0) — i.e. every same-mesh character —
              // collides on ONE snapshot and mixes their bones, which is the
              // "Prev-Bone rarely works" failure. If the game rotates a ring of
              // bone buffers for a single character, each ring slot gets its own
              // snapshot (prev becomes ring-period stale, but never MIXED across
              // characters).
              const uint64_t gbk = (uint64_t)(uintptr_t)gb;
              // ── RING COLLAPSE + full-entropy key ──
              // The game rotates a RING of per-frame bone buffers: the same mesh
              // binds a DIFFERENT bone handle every frame (pool addresses cycle
              // through the low bits). Mask the ROTATING low bits of the bone
              // handle BEFORE mixing so the whole ring collapses to ONE snapshot
              // per mesh (cur = latest pose each frame, prev = last frame's pose).
              // The stable per-mesh identity (b0 + vb0) is mixed at FULL entropy
              // with a proper 64-bit mix (murmur3 finalizer). The old boost
              // hash_combine left the key's high bits constant-dominated (every
              // object shared the same 0xCD94... prefix), so after masking only
              // ~5 bits distinguished objects -> DIFFERENT meshes collided and
              // the promoted prev-bone picked up a neighbour's skeleton (the
              // robot's static arms re-skinned ~15-20 units away).
              const auto mix_key = [](uint64_t x) {
                x ^= x >> 33; x *= 0xff51afd7ed558ccdULL;
                x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
                x ^= x >> 33;
                return x;
              };
              const uint64_t key =
                  mix_key(b0k ^ mix_key(vbk) ^ mix_key(gbk & ~0x3FFFFFull));
              // ── Diag (throttled): which key component cycles (b0 / vb0 /
              // bone handle). Confirms the ring composition for the next log. ──
              if (PhasebDbgActive()) {
                if (DiagCtxActive(d)) {
                  char rline2[256];
                  snprintf(rline2, sizeof(rline2),
                           "[DLAA] ring b0=0x%llX vb=0x%llX bone=0x%llX key=0x%llX size=%u",
                           (unsigned long long)b0k, (unsigned long long)vbk,
                           (unsigned long long)gbk, (unsigned long long)key, gd.ByteWidth);
                  MotionReportLog(reshade::log::level::info, rline2);
                } else {
                  LogThrottled("ring-components", reshade::log::level::info, 1u, 30u,
                               "[DLAA] ring b0=0x%llX vb=0x%llX bone=0x%llX key=0x%llX size=%u",
                               (unsigned long long)b0k, (unsigned long long)vbk,
                               (unsigned long long)gbk, (unsigned long long)key, gd.ByteWidth);
                }
              }
              // ── Mode 6 draw-identity diag: log WHICH patched draw is bound
              // (vh / ph / key / bone handle) and the VP row0 (cb0[10]) it would
              // project with. The mode-6 motionBuf center shows curNDC.x pinned
              // at ~+0.937 (off-screen right) while prevNDC.x ~ 0 — the cur skin
              // reads a WRONG t0 at the draw that writes the center pixel. This
              // line names that draw so we can see whether it's the main VP
              // (m00~-1.38, m03~+80.9) or a different pass/VP, and which bone
              // handle is bound. Throttled lightly so the whole pass is visible. ──
              if (g_phaseb_vel_debug > 5.5f && shader_injection.dlaa_phaseb_debug_logging > 0.5f) {
                auto* pstate = renodx::utils::shader::GetCurrentState(cmd_list);
                uint32_t pvh = pstate ? renodx::utils::shader::GetCurrentVertexShaderHash(pstate) : 0u;
                uint32_t pph = pstate ? renodx::utils::shader::GetCurrentPixelShaderHash(pstate) : 0u;
                float vp_m00 = 0.f, vp_m03 = 0.f;
                if (b0) {
                  D3D11_BUFFER_DESC bd2 = {};
                  b0->GetDesc(&bd2);
                  UINT off = 160u;  // c10 = byte offset 160 (4 floats * 10)
                  if (off + 64u > bd2.ByteWidth) off = 0u;
                  D3D11_BUFFER_DESC sd2 = {};
                  sd2.ByteWidth = 64u; sd2.Usage = D3D11_USAGE_STAGING; sd2.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                  ID3D11Buffer* st2 = nullptr;
                  if (SUCCEEDED(reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native())
                                    ->CreateBuffer(&sd2, nullptr, &st2))) {
                    D3D11_BOX box = {off, 0, 0, off + 64u, 1, 1};
                    ctx->CopySubresourceRegion(st2, 0, 0, 0, 0, b0, 0, &box);
                    D3D11_MAPPED_SUBRESOURCE mm2 = {};
                    if (SUCCEEDED(ctx->Map(st2, 0, D3D11_MAP_READ, 0, &mm2))) {
                      const float* f2 = static_cast<const float*>(mm2.pData);
                      vp_m00 = f2[0]; vp_m03 = f2[3];
                      ctx->Unmap(st2, 0);
                    }
                    st2->Release();
                  }
                }
                LogThrottled(ThrottleKey("mode6-draw", pvh, pph).c_str(),
                             reshade::log::level::info, 1u, 15u,
                             "[DLAA] mode6 draw vs=0x%08X ps=0x%08X bone=0x%llX key=0x%llX vp=(%+.4f,%+.4f)",
                             pvh, pph, (unsigned long long)gbk, (unsigned long long)key,
                             vp_m00, vp_m03);
              }
              cpu_query.Stop();
              ScopedCpuTimer cpu_snap(kCpuBvsSnap);
              DeviceData::PrevBoneSnap* snap =
                  EnsurePrevBoneSnap(cmd_list->get_device(), d, key, gd.ByteWidth);
              cpu_snap.Stop();
              // Phase B diagnostic: which bones are shared across keys (sharing)
              // and which keys rotate through multiple bone handles (ring).
              if (PhasebDbgActive()) {
                d->diag_bone_keys[gbk].insert(key);
                d->diag_key_bones[key].insert(gbk);
              }
              if (snap) {
                const DeviceData::MeshGroupKey mesh_group{b0k, vbk, vb_stride, vb_offset, gd.ByteWidth};
                // Identical predicate to the old O(all snaps) own scan: a snap
                // qualifies for the same-mesh ambiguity only when one of its prev
                // slots is provably its own pose from exactly the previous frame.
                const auto qualifies = [&](const DeviceData::PrevBoneSnap& candidate, uint64_t candidate_key) {
                  for (const auto& meta : candidate.prev_meta) {
                    if (meta.owner == candidate_key && meta.serial == candidate.serial && meta.bone != 0u &&
                        meta.frame == d->frame_index - 1u)
                      return true;
                  }
                  return false;
                };
                // One lazy rebuild per frame, shared by the own check and the
                // alternate path. Group membership uses each snap's live mesh
                // fields, so a stale index is rebuilt from those fields.
                const auto ensure_bone_group_index = [&]() {
                  if (!d->bone_group_index_dirty && d->bone_group_index_frame == d->frame_index) return;
                  d->bone_group_qualified.clear();
                  for (auto& [candidate_key, candidate] : d->prev_bone_snaps) {
                    if (!qualifies(candidate, candidate_key)) continue;
                    d->bone_group_qualified[DeviceData::MeshGroupKey{candidate.mesh_b0, candidate.mesh_vb,
                                                                     candidate.mesh_stride,
                                                                     candidate.mesh_offset, candidate.size}]
                        .emplace_back(candidate_key, &candidate);
                  }
                  d->bone_group_index_frame = d->frame_index;
                  d->bone_group_index_dirty = false;
                };
                // Mesh fields are live (set every draw), so a snap switching mesh
                // while the index is live for this frame must move its entry; a
                // stale index is rebuilt from these live fields at the check.
                const DeviceData::MeshGroupKey previous_group{snap->mesh_b0, snap->mesh_vb, snap->mesh_stride,
                                                             snap->mesh_offset, snap->size};
                if (d->frame_index > 0u && !d->bone_group_index_dirty &&
                    d->bone_group_index_frame == d->frame_index && !(previous_group == mesh_group) &&
                    qualifies(*snap, key)) {
                  const auto previous_members = d->bone_group_qualified.find(previous_group);
                  if (previous_members != d->bone_group_qualified.end()) {
                    auto& members = previous_members->second;
                    for (auto member = members.begin(); member != members.end(); ++member) {
                      if (member->first != key) continue;
                      members.erase(member);
                      break;
                    }
                  }
                  d->bone_group_qualified[mesh_group].emplace_back(key, snap);
                }
                snap->mesh_b0 = b0k;
                snap->mesh_vb = vbk;
                snap->mesh_stride = vb_stride;
                snap->mesh_offset = vb_offset;
                // Refresh cur with the game's CURRENT bones at EVERY draw.
                // The game can update the bone buffer in place DURING the frame
                // (an early pass may draw the character before the final pose
                // is written), so capturing once per frame at the FIRST draw
                // left cur (and therefore prev) holding a STALE early pose
                // (measured ~8 frames behind the current pose). The stale
                // delta came out ~0.9 NDC instead of ~0.04 NDC, blew past the
                // 1000px robustness cap, and every character pixel fell back
                // to the camera path ("same as camera" at normal distance).
                // Overwriting cur at every draw keeps cur = the LATEST bones;
                // the prev <- cur promotion happens at PRESENT
                // (CapturePrevBones), so t1 = prev = the PREVIOUS frame's
                // FINAL pose = truly 1 frame old for the main-pass draws.
                const uint64_t prev_last_draw = snap->last_draw_frame;
                ScopedCpuTimer cpu_capture(kCpuBvsCapture);
                // Round-robin capture: write THIS frame's bones into slot rr and
                // advance the cursor. Same-mesh instances (e.g. two identical
                // robots) share ONE snapshot, so consecutive draws rotate through
                // the K cur slots; at present all K are promoted and the patched
                // VS picks the slot whose ROOT bone is nearest its own (mirrors
                // the rigid path's World nearest-match).
                const uint32_t cap_slot = snap->rr % DeviceData::kBoneSlots;
                snap->rr = (snap->rr + 1u) % DeviceData::kBoneSlots;
                if (snap->cur_buffer[cap_slot]) ctx->CopyResource(snap->cur_buffer[cap_slot], gb);
                snap->slot_meta[cap_slot] = {key, gbk, d->frame_index, ++snap->cap_seq, snap->serial};
                const auto root_it = d->bone_root_cache.find(gbk);
                if (root_it != d->bone_root_cache.end()) {
                  memcpy(snap->slot_meta[cap_slot].root, root_it->second.data(), 64u);
                  snap->slot_meta[cap_slot].root_valid = true;
                }
                cpu_capture.Stop();
                // OPT 1: mark this snap's cur as refreshed during THIS present
                // cycle, so CapturePrevBones promotes exactly the snaps that
                // were actually drawn (frame counters are unreliable at present
                // time — see CapturePrevBones).
                snap->drawn_since_last_present = true;
                snap->last_draw_frame = d->frame_index;
                // ── Strict per-slot ownership: a prev slot is usable only when
                // its owner key, serial, and bone handle prove it is this
                // object's pose from exactly the previous frame. Zero, stale,
                // mismatched, or multi-handle (ambiguous co-tenant) slots are
                // rejected; the draw then binds no real prev and the motion
                // target is not appended, so the pixel keeps camera/depth MV.
                ScopedCpuTimer cpu_own(kCpuBvsOwn);
                const uint64_t snap_age = snap->prev_capture_frame
                                              ? (d->frame_index - snap->prev_capture_frame)
                                              : UINT64_MAX;
                int own_sel = -1;
                int own_reason = 4;
                {
                  const uint64_t f = d->frame_index;
                  int newest = -1;
                  uint64_t newest_seq = 0u;
                  uint64_t bones[DeviceData::kBoneSlots] = {};
                  uint32_t nb = 0u;
                  uint32_t valid_slots = 0u;
                  bool saw_owner = false;
                  bool saw_frame = false;
                  for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
                    const auto& pm = snap->prev_meta[s];
                    if (pm.owner == 0u || pm.bone == 0u) continue;
                    if (pm.owner != key || pm.serial != snap->serial) continue;
                    saw_owner = true;
                    if (f < 1u || f - pm.frame != 1u) continue;
                    saw_frame = true;
                    ++valid_slots;
                    bool known = false;
                    for (uint32_t i = 0u; i < nb; ++i)
                      if (bones[i] == pm.bone) {
                        known = true;
                        break;
                      }
                    if (!known && nb < DeviceData::kBoneSlots) bones[nb++] = pm.bone;
                    if (newest < 0 || pm.seq > newest_seq) {
                      newest = (int)s;
                      newest_seq = pm.seq;
                    }
                  }
                  if (!saw_owner)
                    own_reason = 2;
                  else if (!saw_frame)
                    own_reason = 1;
                  else if (nb > 1u || valid_slots > 1u)
                    own_reason = 3;
                  else {
                    own_sel = newest;
                    own_reason = 0;
                  }
                }
                // A unique slot within this address group is not necessarily
                // unique for the mesh: another address group may contain a
                // different instance from the same previous frame.
                if (own_sel >= 0 && d->frame_index > 0u) {
                  ensure_bone_group_index();
                  const auto group_members = d->bone_group_qualified.find(mesh_group);
                  const uint32_t count = (group_members != d->bone_group_qualified.end())
                                             ? static_cast<uint32_t>(group_members->second.size())
                                             : 0u;
                  const bool self_qualifies = qualifies(*snap, key);
                  const bool indexed_other = count > (self_qualifies ? 1u : 0u);
                  // Debug cross-check: run the old full scan and report any
                  // disagreement instead of trusting the index silently.
                  if (g_char_motion_debug > 0.5f) {
                    bool scanned_other = false;
                    for (const auto& [candidate_key, candidate] : d->prev_bone_snaps) {
                      if (candidate_key == key || candidate.mesh_b0 != b0k || candidate.mesh_vb != vbk || candidate.mesh_stride != vb_stride || candidate.mesh_offset != vb_offset || candidate.size != gd.ByteWidth) continue;
                      if (qualifies(candidate, candidate_key)) {
                        scanned_other = true;
                        break;
                      }
                    }
                    if (scanned_other != indexed_other) {
                      LogThrottled(ThrottleKey("bone-group-index", (uint32_t)key, (uint32_t)(key >> 32u)).c_str(),
                                   reshade::log::level::warning, 1u, 200u,
                                   "[DLAA] bone group index mismatch f=%u key=0x%llX count=%u self=%d indexed=%d scanned=%d",
                                   d->frame_index, (unsigned long long)key, count, (int)self_qualifies,
                                   (int)indexed_other, (int)scanned_other);
                    }
                  }
                  if (indexed_other) {
                    own_sel = -1;
                    own_reason = 3;
                  }
                }
                if (g_char_motion_debug > 0.5f) {
                  for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
                    const auto& meta = snap->prev_meta[s];
                    LogThrottled(ThrottleKey("report-bone-slot", (uint32_t)key,
                                             (uint32_t)(key >> 32u), s, (uint32_t)own_reason)
                                     .c_str(),
                                 reshade::log::level::info, 1u, 200u,
                                 "[DLAA] bone-slot f=%u vs=0x%08X ps=0x%08X key=0x%llX currentBone=0x%llX serial=%llu slot=%u owner=0x%llX bone=0x%llX frame=%llu seq=%llu serial=%llu selected=%d reason=%d",
                                 d->frame_index, vh, CurrentPsHash(cmd_list, d), (unsigned long long)key,
                                 (unsigned long long)gbk, (unsigned long long)snap->serial, s,
                                 (unsigned long long)meta.owner, (unsigned long long)meta.bone,
                                 (unsigned long long)meta.frame, (unsigned long long)meta.seq,
                                 (unsigned long long)meta.serial, own_sel, own_reason);
                  }
                }
                own_sel_slot = own_sel;
                cpu_own.Stop();
                if (own_sel >= 0) {
                  bound_snap = snap;
                  d->skinned_po_motion_valid = true;
                } else {
                  ScopedCpuTimer cpu_alt(kCpuBvsAlt);
                  bound_snap = nullptr;
                  snap_miss_reason = 7;
                  d->skinned_po_motion_valid = false;
                  // Other address groups for the same mesh can hold the
                  // previous frame when the game's bone-buffer ring crosses
                  // the address mask boundary. Only accept a unique, close
                  // root transform from an exactly previous-frame snapshot.
                  auto* native_device = reinterpret_cast<ID3D11Device*>(cmd_list->get_device()->get_native());
                  ID3D11Buffer* readback = nullptr;
                  bool has_candidate = false;
                  if (d->frame_index > 0u) {
                    ensure_bone_group_index();
                    const auto group_members = d->bone_group_qualified.find(mesh_group);
                    has_candidate =
                        group_members != d->bone_group_qualified.end() && !group_members->second.empty();
                    // Debug cross-check: run the old full scan and report any
                    // disagreement instead of trusting the index silently.
                    if (g_char_motion_debug > 0.5f) {
                      bool scanned_candidate = false;
                      for (const auto& [candidate_key, candidate] : d->prev_bone_snaps) {
                        if (candidate.mesh_b0 != b0k || candidate.mesh_vb != vbk || candidate.mesh_stride != vb_stride || candidate.mesh_offset != vb_offset || candidate.size != gd.ByteWidth) continue;
                        for (const auto& meta : candidate.prev_meta) {
                          if (meta.owner == candidate_key && meta.serial == candidate.serial && meta.bone != 0u && meta.frame == d->frame_index - 1u) {
                            scanned_candidate = true;
                            break;
                          }
                        }
                        if (scanned_candidate) break;
                      }
                      if (scanned_candidate != has_candidate) {
                        LogThrottled(ThrottleKey("bone-group-alt", (uint32_t)key, (uint32_t)(key >> 32u)).c_str(),
                                     reshade::log::level::warning, 1u, 200u,
                                     "[DLAA] bone group alt index mismatch f=%u key=0x%llX indexed=%d scanned=%d",
                                     d->frame_index, (unsigned long long)key, (int)has_candidate,
                                     (int)scanned_candidate);
                      }
                    }
                  }
                  if (has_candidate && native_device) {
                    auto read_root = [&](ID3D11Buffer* source, const float* cpu_root, float* matrix) {
                      if (cpu_root) {
                        memcpy(matrix, cpu_root, 64u);
                        for (uint32_t i = 0; i < 16u; ++i) {
                          if (!std::isfinite(matrix[i])) return false;
                        }
                        ++d->dlaa_diag.bone_root_cpu;
                        return true;
                      }
                      if (!source) return false;
                      if (!readback) {
                        D3D11_BUFFER_DESC read_desc = {};
                        read_desc.ByteWidth = 64u;
                        read_desc.Usage = D3D11_USAGE_STAGING;
                        read_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                        if (FAILED(native_device->CreateBuffer(&read_desc, nullptr, &readback))) return false;
                      }
                      D3D11_BOX box = {0u, 0u, 0u, 64u, 1u, 1u};
                      ctx->CopySubresourceRegion(readback, 0u, 0u, 0u, 0u, source, 0u, &box);
                      D3D11_MAPPED_SUBRESOURCE mapped = {};
                      if (FAILED(ctx->Map(readback, 0u, D3D11_MAP_READ, 0u, &mapped))) return false;
                      memcpy(matrix, mapped.pData, 64u);
                      ctx->Unmap(readback, 0u);
                      for (uint32_t i = 0; i < 16u; ++i) {
                        if (!std::isfinite(matrix[i])) return false;
                      }
                      ++d->dlaa_diag.bone_root_gpu;
                      return true;
                    };
                    float current_root[16] = {};
                    float best_distance = 0.0025f;
                    float second_distance = 1e30f;
                    DeviceData::PrevBoneSnap* best_snap = nullptr;
                    int best_slot = -1;
                    bool candidates_read = true;
                    const auto current_root_it = d->bone_root_cache.find(gbk);
                    const float* current_cpu_root =
                        (current_root_it != d->bone_root_cache.end()) ? current_root_it->second.data() : nullptr;
                    if (read_root(gb, current_cpu_root, current_root) && d->frame_index > 0u) {
                      const auto group_members = d->bone_group_qualified.find(mesh_group);
                      if (group_members != d->bone_group_qualified.end()) {
                        for (const auto& [candidate_key, candidate_ptr] : group_members->second) {
                          auto& candidate = *candidate_ptr;
                          for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
                            const auto& meta = candidate.prev_meta[s];
                            if (meta.owner != candidate_key || meta.serial != candidate.serial || meta.bone == 0u || meta.frame != d->frame_index - 1u) continue;
                            float previous_root[16] = {};
                            if (!read_root(candidate.prev_buffer[s],
                                           (meta.root_valid ? meta.root : nullptr), previous_root)) {
                              candidates_read = false;
                              break;
                            }
                            float distance = 0.f;
                            float rotation_difference = 0.f;
                            for (uint32_t row = 0u; row < 3u; ++row) {
                              const float delta = current_root[row * 4u + 3u] - previous_root[row * 4u + 3u];
                              distance += delta * delta;
                              for (uint32_t col = 0u; col < 3u; ++col) {
                                const float rotation_delta = current_root[row * 4u + col] - previous_root[row * 4u + col];
                                rotation_difference += rotation_delta * rotation_delta;
                              }
                            }
                            if (rotation_difference > 0.04f) continue;
                            if (distance < best_distance) {
                              if (best_snap) {
                                second_distance = best_distance;
                              }
                              best_distance = distance;
                              best_snap = &candidate;
                              best_slot = (int)s;
                            } else if (distance < second_distance) {
                              second_distance = distance;
                            }
                          }
                          if (!candidates_read) break;
                        }
                      }
                    }
                    if (readback) readback->Release();
                    if (candidates_read && best_snap && second_distance - best_distance > 0.0001f) {
                      bound_snap = best_snap;
                      own_sel_slot = best_slot;
                      snap_miss_reason = 0;
                      d->skinned_po_motion_valid = true;
                      if (g_char_motion_debug > 0.5f) {
                        LogThrottled(ThrottleKey("report-alternate", vh, (uint32_t)key, (uint32_t)(key >> 32u)).c_str(),
                                     reshade::log::level::info, 1u, 200u,
                                     "[DLAA] alternate f=%u vs=0x%08X ps=0x%08X key=0x%llX candidate=0x%llX slot=%d rootDistance=%.5f secondDistance=%.5f",
                                     d->frame_index, vh, CurrentPsHash(cmd_list, d), (unsigned long long)key,
                                     (unsigned long long)best_snap->prev_meta[best_slot].owner, best_slot,
                                     std::sqrt(best_distance), std::sqrt(second_distance));
                      }
                    }
                  }
                }
                own_reason_code = own_reason;
                // ── Diag (throttled per key): the snapshot's prev-bone
                // freshness/state at THIS draw. age = frames since the prev
                // content was captured; captured = this draw is the first draw
                // of the frame for this key (cur refreshed from the game's t0);
                // refreshed = strict ownership rejected this draw so the object
                // path is suppressed and the pixel falls back to camera/depth MV.
                if (DiagCtxActive(d) || shader_injection.dlaa_phaseb_debug_logging > 0.5f) {
                  const bool captured_this = (prev_last_draw != d->frame_index);
                  const bool refreshed_this = (own_sel_slot < 0);
                  if (DiagCtxActive(d)) {
                    char sline[256];
                    snprintf(sline, sizeof(sline),
                             "[DLAA] snap vs=0x%08X key=0x%llX age=%llu cap=%d refr=%d "
                             "prevCapF=%llu lastDraw=%llu size=%u",
                             vh, (unsigned long long)key, (unsigned long long)snap_age,
                             (int)captured_this, (int)refreshed_this,
                             (unsigned long long)snap->prev_capture_frame,
                             (unsigned long long)snap->last_draw_frame, snap->size);
                    MotionReportLog(reshade::log::level::info, sline);
                  } else {
                    LogThrottled(ThrottleKey("snap-state", vh, (uint32_t)key,
                                             (uint32_t)(key >> 32)).c_str(),
                                 reshade::log::level::info, 1u, 120u,
                                 "[DLAA] snap vs=0x%08X key=0x%llX age=%llu cap=%d refr=%d "
                                 "prevCapF=%llu lastDraw=%llu size=%u",
                                 vh, key, snap_age, (int)captured_this, (int)refreshed_this,
                                 snap->prev_capture_frame, snap->last_draw_frame, snap->size);
                  }
                }
                if (DiagCtxActive(d) ||
                    shader_injection.dlaa_phaseb_debug_logging > 0.5f) {
                  uint64_t so = 0u, sb = 0u, sf = 0u, ss = 0u, sl = 0u;
                  if (own_sel_slot >= 0) {
                    const auto& sm = snap->prev_meta[(uint32_t)own_sel_slot];
                    so = sm.owner; sb = sm.bone; sf = sm.frame; ss = sm.seq; sl = sm.serial;
                  }
                  if (DiagCtxActive(d)) {
                    char oline[256];
                    snprintf(oline, sizeof(oline),
                             "[DLAA] own vs=0x%08X key=0x%llX bone=0x%llX frame=%u sel=%d "
                             "owner=0x%llX obone=0x%llX oframe=%llu oseq=%llu oserial=%llu ok=%d rsn=%d",
                             vh, (unsigned long long)key, (unsigned long long)gbk, d->frame_index,
                             own_sel_slot, (unsigned long long)so, (unsigned long long)sb,
                             (unsigned long long)sf, (unsigned long long)ss, (unsigned long long)sl,
                             (int)(own_sel_slot >= 0), own_reason_code);
                    MotionReportLog(reshade::log::level::info, oline);
                  } else {
                    LogThrottled(ThrottleKey("snap-own", vh, (uint32_t)key,
                                             (uint32_t)(key >> 32u)).c_str(),
                                 reshade::log::level::info, 1u, 120u,
                                 "[DLAA] own vs=0x%08X key=0x%llX bone=0x%llX frame=%u sel=%d "
                                 "owner=0x%llX obone=0x%llX oframe=%llu oseq=%llu oserial=%llu ok=%d rsn=%d",
                                 vh, (unsigned long long)key, (unsigned long long)gbk, d->frame_index,
                                 own_sel_slot, (unsigned long long)so, (unsigned long long)sb,
                                 (unsigned long long)sf, (unsigned long long)ss, (unsigned long long)sl,
                                 (int)(own_sel_slot >= 0), own_reason_code);
                  }
                }
                // ── Robot hash-gated diagnostic ──
                // The robot (VS 0x2485824C -> 0x67182A05) draws its BODY
                // (PS 0x657DB305) and ARMS (PS 0x1D60B0C2) with the SAME
                // skinned VS but DIFFERENT meshes (different vb0 => different
                // bone-snapshot keys). The arms emit a WRONG MV while the robot
                // is static. Log, per robot draw (1/sec each), the snapshot key
                // components + the FIRST bone's translation (game=cur vs
                // promoted prev) so we can see whether the arms' prev-bone
                // snapshot is stale or contaminated (age > 2, or prev != cur).
                {
                  const uint32_t ph_robot = CurrentPsHash(cmd_list, d);
                  if (PhasebDbgActive() &&
                      (vh == 0x2485824Cu || vh == 0x67182A05u ||
                       ph_robot == 0x657DB305u || ph_robot == 0x1D60B0C2u)) {
                    const uint64_t rkey = ((uint64_t)vh << 32u) | ph_robot;
                    auto& rlast = d->diag_robot_last_frame[rkey];
                    if (d->frame_index - rlast >= 60u) {
                      rlast = d->frame_index;
                      auto* ndev3 = reinterpret_cast<ID3D11Device*>(
                          cmd_list->get_device()->get_native());
                      auto read_bone_t = [&](ID3D11Buffer* src, float out[3]) {
                        out[0] = out[1] = out[2] = 0.f;
                        if (!ndev3 || !src) return;
                        D3D11_BUFFER_DESC sd3 = {};
                        sd3.ByteWidth = 64u;
                        sd3.Usage = D3D11_USAGE_STAGING;
                        sd3.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                        ID3D11Buffer* st3 = nullptr;
                        if (FAILED(ndev3->CreateBuffer(&sd3, nullptr, &st3))) return;
                        D3D11_BOX box3 = {0, 0, 0, 64u, 1, 1};
                        ctx->CopySubresourceRegion(st3, 0, 0, 0, 0, src, 0, &box3);
                        D3D11_MAPPED_SUBRESOURCE mm3 = {};
                        if (SUCCEEDED(ctx->Map(st3, 0, D3D11_MAP_READ, 0, &mm3))) {
                          const float* f3 = static_cast<const float*>(mm3.pData);
                          out[0] = f3[3]; out[1] = f3[7]; out[2] = f3[11];
                          ctx->Unmap(st3, 0);
                        }
                        st3->Release();
                      };
                      float gt[3] = {};
                      float pt[DeviceData::kBoneSlots][3] = {};
                      read_bone_t(gb, gt);
                      for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s)
                        read_bone_t(snap->prev_buffer[s], pt[s]);
                      // Nearest prev slot to the game root (the VS picks this on-GPU).
                      float best_t[3] = {}; float best_d = 1e30f;
                      for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
                        float dx = pt[s][0]-gt[0], dy = pt[s][1]-gt[1], dz = pt[s][2]-gt[2];
                        float d = dx*dx+dy*dy+dz*dz;
                        if (d < best_d) { best_d = d; best_t[0]=pt[s][0]; best_t[1]=pt[s][1]; best_t[2]=pt[s][2]; }
                      }
                      char rline[720];
                      snprintf(rline, sizeof(rline),
                        "[DLAA] robot vs=0x%08X ps=0x%08X key=0x%llX b0=0x%llX vb=0x%llX bone=0x%llX age=%llu cap=%d refr=%d game=(%+.4f,%+.4f,%+.4f) p0=(%+.4f,%+.4f,%+.4f) p1=(%+.4f,%+.4f,%+.4f) p2=(%+.4f,%+.4f,%+.4f) p3=(%+.4f,%+.4f,%+.4f) dBone=(%+.4f,%+.4f,%+.4f)",
                        vh, ph_robot, (unsigned long long)key,
                        (unsigned long long)b0k, (unsigned long long)vbk,
                        (unsigned long long)gbk, (unsigned long long)snap_age,
                        (int)(prev_last_draw != d->frame_index), (int)(own_sel_slot < 0),
                        gt[0], gt[1], gt[2],
                        pt[0][0], pt[0][1], pt[0][2], pt[1][0], pt[1][1], pt[1][2],
                        pt[2][0], pt[2][1], pt[2][2], pt[3][0], pt[3][1], pt[3][2],
                        best_t[0]-gt[0], best_t[1]-gt[1], best_t[2]-gt[2]);
                      MotionReportLog(reshade::log::level::info, rline);
                    }
                  }
                }
                // Sample each snapshot at most once per 60 frames outside a burst
                // context; each sample performs five synchronous GPU readbacks.
                {
                  const uint32_t ph_char = CurrentPsHash(cmd_list, d);
                  if (g_char_motion_debug > 0.5f) {
                    const bool cd_anomaly = (own_sel_slot < 0) || snap_age != 1u;
                    const uint64_t cd_last = snap->charmv_last_log_frame;
                    const bool cd_recent = cd_last != 0u &&
                                           (d->frame_index - cd_last) < 60u;
                    if (!cd_recent || DiagCtxActive(d)) {
                      auto* ndev3 = reinterpret_cast<ID3D11Device*>(
                          cmd_list->get_device()->get_native());
                      auto read_bone_t = [&](ID3D11Buffer* src, float out[3]) {
                        out[0] = out[1] = out[2] = 0.f;
                        if (!ndev3 || !src) return false;
                        D3D11_BUFFER_DESC sd3 = {};
                        sd3.ByteWidth = 64u;
                        sd3.Usage = D3D11_USAGE_STAGING;
                        sd3.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                        ID3D11Buffer* st3 = nullptr;
                        if (FAILED(ndev3->CreateBuffer(&sd3, nullptr, &st3))) return false;
                        D3D11_BOX box3 = {0, 0, 0, 64u, 1, 1};
                        ctx->CopySubresourceRegion(st3, 0, 0, 0, 0, src, 0, &box3);
                        D3D11_MAPPED_SUBRESOURCE mm3 = {};
                        const bool mapped = SUCCEEDED(ctx->Map(st3, 0, D3D11_MAP_READ, 0, &mm3));
                        if (mapped) {
                          const float* f3 = static_cast<const float*>(mm3.pData);
                          out[0] = f3[3]; out[1] = f3[7]; out[2] = f3[11];
                          ctx->Unmap(st3, 0);
                        }
                        st3->Release();
                        return mapped;
                      };
                      float gt[3] = {};
                      float pt[DeviceData::kBoneSlots][3] = {};
                      uint32_t readback_mask = read_bone_t(gb, gt) ? 1u : 0u;
                      for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
                        if (read_bone_t(snap->prev_buffer[s], pt[s])) readback_mask |= 2u << s;
                      }
                      // Compare all previous roots; the actual bound slot is own_sel_slot.
                      uint32_t best_slot = 0u; float best_d = 1e30f;
                      for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
                        float dx = pt[s][0]-gt[0], dy = pt[s][1]-gt[1], dz = pt[s][2]-gt[2];
                        float d = dx*dx+dy*dy+dz*dz;
                        if (d < best_d) { best_d = d; best_slot = s; }
                      }
                      const float dbx = pt[best_slot][0]-gt[0];
                      const float dby = pt[best_slot][1]-gt[1];
                      const float dbz = pt[best_slot][2]-gt[2];
                      const bool cd_big = dbx > 0.005f || dbx < -0.005f ||
                                          dby > 0.005f || dby < -0.005f ||
                                          dbz > 0.005f || dbz < -0.005f;
                      if (DiagCtxActive(d) || cd_anomaly || cd_big ||
                          best_slot != 0u || cd_last == 0u || !cd_recent) {
                        char cline[1100];
                        snprintf(cline, sizeof(cline),
                                 "[DLAA] charmv vs=0x%08X ps=0x%08X f=%llu key=0x%llX b0=0x%llX vb=0x%llX bone=0x%llX stride=%u offset=%u reason=%d sel=%d rr=%u cap=%u age=%llu refr=%d real=%d readbackMask=0x%X game=(%+.4f,%+.4f,%+.4f) p0=(%+.4f,%+.4f,%+.4f) p1=(%+.4f,%+.4f,%+.4f) p2=(%+.4f,%+.4f,%+.4f) p3=(%+.4f,%+.4f,%+.4f) best=%u d=%.4f dBone=(%+.4f,%+.4f,%+.4f)",
                                 vh, ph_char, (unsigned long long)d->frame_index,
                                 (unsigned long long)key, (unsigned long long)b0k, (unsigned long long)vbk,
                                 (unsigned long long)gbk, vb_stride, vb_offset, own_reason_code, own_sel_slot, snap->rr, cap_slot,
                                 (unsigned long long)snap_age, (int)(own_sel_slot < 0),
                                 (int)(bound_snap != nullptr), readback_mask,
                                 gt[0], gt[1], gt[2],
                                 pt[0][0], pt[0][1], pt[0][2], pt[1][0], pt[1][1], pt[1][2],
                                 pt[2][0], pt[2][1], pt[2][2], pt[3][0], pt[3][1], pt[3][2],
                                 best_slot, best_d, dbx, dby, dbz);
                        MotionReportLog(reshade::log::level::info, cline);
                        snap->charmv_last_log_frame = d->frame_index;
                      }
                    }
                  }
                }
                // ── Diag (1/sec): confirm the game bone buffer + our prev
                // snapshot hold REAL affine matrices. Identity/zero prev =>
                // degenerate prevClip => E=0. ──
                if (PhasebDbgActive() &&
                    d->frame_index - g_bone_dump_last > 60u) {
                  g_bone_dump_last = d->frame_index;
                  auto* ndev = reinterpret_cast<ID3D11Device*>(
                      cmd_list->get_device()->get_native());
                  DumpBoneFirstMat(ndev, ctx, gb, "game");
                  DumpBoneFirstMat(ndev, ctx, snap->prev_buffer[0], "prev0");
                }
                // ── Diag (1/sec): what prevVP (cb1) and the game's b0 c10..13
                // ACTUALLY hold at THIS draw, and the delta the VS would
                // compute for a root-bone vertex. The per-object delta =
                // prevNDC(prevVP x prev-bones) - curNDC(c10..13 x cur-bones);
                // a stale/wrong prevVP (or a non-VP c10..13) produces a large
                // rigid-body offset instead of per-limb motion (the ~-0.9 NDC
                // uniform delta we observe). These reads are the EXACT
                // matrices the two passes multiply by. ──
                if (PhasebDbgActive() &&
                    d->frame_index - g_cb_diag_last > 60u) {
                  g_cb_diag_last = d->frame_index;
                  auto* ndev2 = reinterpret_cast<ID3D11Device*>(
                      cmd_list->get_device()->get_native());
                  auto read_cb = [&](ID3D11Buffer* src, UINT byte_off, float* out16) {
                    if (!ndev2 || !src || !out16) return;
                    D3D11_BUFFER_DESC sbd = {};
                    sbd.ByteWidth = 64u;
                    sbd.Usage = D3D11_USAGE_STAGING;
                    sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    ID3D11Buffer* st = nullptr;
                    if (FAILED(ndev2->CreateBuffer(&sbd, nullptr, &st))) return;
                    D3D11_BOX box = {byte_off, 0, 0, byte_off + 64u, 1, 1};
                    ctx->CopySubresourceRegion(st, 0, 0, 0, 0, src, 0, &box);
                    D3D11_MAPPED_SUBRESOURCE mm = {};
                    if (SUCCEEDED(ctx->Map(st, 0, D3D11_MAP_READ, 0, &mm))) {
                      memcpy(out16, mm.pData, 64u);
                      ctx->Unmap(st, 0);
                    }
                    st->Release();
                  };
                  float cb1m[16] = {}, b0m[16] = {}, gb_m[16] = {}, pb_m[16] = {};
                  if (d->prev_vp_cb) read_cb(d->prev_vp_cb, 0u, cb1m);
                  if (b0) {
                    D3D11_BUFFER_DESC gd2 = {};
                    b0->GetDesc(&gd2);
                    UINT off = 160u;  // c10 (byte offset)
                    if (off + 64u > gd2.ByteWidth) off = 0u;
                    read_cb(b0, off, b0m);
                  }
                  read_cb(gb, 0u, gb_m);
                  read_cb(snap->prev_buffer[0], 0u, pb_m);
                  const float* f = cb1m;
                  char cb1line[340];
                  snprintf(cb1line, sizeof(cb1line),
                           "[DLAA] draw cb1(prevVP)=[%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f]",
                           f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7],
                           f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15]);
                  MotionReportLog(reshade::log::level::info, cb1line);
                  const float* g = b0m;
                  char b0line[340];
                  snprintf(b0line, sizeof(b0line),
                           "[DLAA] draw b0 c10..13=[%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f]",
                           g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7],
                           g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
                  MotionReportLog(reshade::log::level::info, b0line);
                  // Simulate the VS for a vertex at the root-bone translation:
                  // curClip = c10..13 x gameRoot, prevClip = cb1 x prevRoot.
                  auto project = [](const float* m, const float* p, float* ndc) {
                    float cx = m[0]*p[0] + m[1]*p[1] + m[2]*p[2] + m[3];
                    float cy = m[4]*p[0] + m[5]*p[1] + m[6]*p[2] + m[7];
                    float cw = m[12]*p[0] + m[13]*p[1] + m[14]*p[2] + m[15];
                    if (cw != 0.f) { ndc[0] = cx/cw; ndc[1] = cy/cw; }
                    else { ndc[0] = ndc[1] = 0.f; }
                  };
                  float curN[2], prevN[2];
                  project(b0m, gb_m, curN);
                  project(cb1m, pb_m, prevN);
                  char simline[340];
                  snprintf(simline, sizeof(simline),
                           "[DLAA] draw sim: curNDC=(%+.4f,%+.4f) prevNDC=(%+.4f,%+.4f) delta=(%+.4f,%+.4f)  (root-bone vertex; observed motionBuf delta ~(-0.92,-0.35))",
                           curN[0], curN[1], prevN[0], prevN[1],
                           prevN[0]-curN[0], prevN[1]-curN[1]);
                  MotionReportLog(reshade::log::level::info, simline);
                }
              } else {
                snap_miss_reason = 6;
              }
            } else {
              snap_miss_reason = 5;
            }
          } else {
            snap_miss_reason = 4;
          }
          res->Release();
        } else {
          snap_miss_reason = 4;
        }
        game_srv->Release();
      } else {
        snap_miss_reason = 3;
      }
    } else {
      snap_miss_reason = 2;
    }
    if (b0) b0->Release();
    if (vb0) vb0->Release();
    if (PhasebDbgActive()) LogBoneTopology(d);
  } else {
    snap_miss_reason = 1;
  }
  if (g_char_motion_debug > 0.5f && !bound_snap) {
    LogThrottled(ThrottleKey("report-snapshot-missing", vh, CurrentPsHash(cmd_list, d),
                             (uint32_t)snap_miss_reason)
                     .c_str(),
                 reshade::log::level::info, 1u, 200u,
                 "[DLAA] snapshot-missing f=%u vs=0x%08X ps=0x%08X reason=%d ownershipReason=%d",
                 d->frame_index, vh, CurrentPsHash(cmd_list, d), snap_miss_reason, own_reason_code);
  }
  // Per-VS bind accounting: bound_snap is non-null iff a REAL prev-bone
  // snapshot was captured/bound this draw (vs the identity placeholder).
  // Surfaces which VSs drive real prev-bone re-skinning vs identity fallback
  // (garbage prevNDC). Use the LOCAL bound_snap here: the member
  // bound_real_prev_bones is only set after this point (and reset by the
  // restore), so reading it here always reported "identity".
  if (PhasebDbgActive() &&
      shader_injection.dlaa_per_object_motion >= 0.5f)
    d->diag_bind_counts[vh][bound_snap ? 0u : 1u]++;
  // Save the game's current bindings at these slots BEFORE overwriting them:
  // MaybeRestorePatchedBinds (next draw) puts them back so our extra structured
  // SRV / prevVP CB never leak into later draws that read the slot as a
  // Texture2D/other type (that descriptor-kind mismatch TDRs the GPU).
  ScopedCpuTimer cpu_bind(kCpuBvsBind);
  for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
    ID3D11ShaderResourceView* cur_t = nullptr;
    ctx->VSGetShaderResources(it->second.prev_bone_t_slot + s, 1u, &cur_t);
    if (d->prev_bone_saved_srv[s]) d->prev_bone_saved_srv[s]->Release();
    d->prev_bone_saved_srv[s] = cur_t;  // takes the ref
  }
  ID3D11Buffer* cur_b = nullptr;
  ctx->VSGetConstantBuffers(it->second.prev_vp_cb_slot, 1u, &cur_b);
  if (d->prev_vp_saved_cb) d->prev_vp_saved_cb->Release();
  d->prev_vp_saved_cb = cur_b;     // takes the ref
  d->prev_bone_slot = it->second.prev_bone_t_slot;
  d->prev_vp_slot = it->second.prev_vp_cb_slot;
  d->patched_bind_restore_pending = true;
  // Bind all K prev-bone slots: the instance's real prev SRVs when a snapshot
  // was captured this draw, else the identity placeholder at EVERY slot (an
  // unbound structured-buffer slot a patched VS reads is a GPU fault/TDR).
  ID3D11ShaderResourceView* bone_srvs[DeviceData::kBoneSlots];
  for (uint32_t s = 0u; s < DeviceData::kBoneSlots; ++s) {
    ID3D11ShaderResourceView* sv = d->prev_bones_srv;
    if (bound_snap && own_sel_slot >= 0 && bound_snap->prev_srv[(uint32_t)own_sel_slot])
      sv = bound_snap->prev_srv[(uint32_t)own_sel_slot];
    bone_srvs[s] = sv;
    d->last_bound_bone_srv[s] = sv;
  }
  d->bound_real_prev_bones = (bound_snap != nullptr);
  ctx->VSSetShaderResources(it->second.prev_bone_t_slot, DeviceData::kBoneSlots, bone_srvs);
  // PrevVP cbuffer at b#.
  if (d->prev_vp_cb) {
    ID3D11Buffer* cbs[1] = {d->prev_vp_cb};
    ctx->VSSetConstantBuffers(it->second.prev_vp_cb_slot, 1u, cbs);
  }
  cpu_bind.Stop();
  if (PhasebDbgActive()) {
    if (DiagCtxActive(d)) {
      char bline[256];
      snprintf(bline, sizeof(bline),
               "[DLAA] phaseB: bind patched vs=0x%08X cb%u=%s t%u=%s tex%u o%u",
               vh, it->second.prev_vp_cb_slot, d->prev_vp_cb ? "prevVP" : "NONE",
               it->second.prev_bone_t_slot,
               d->bound_real_prev_bones ? "prevBones" : "prevBones(identity)",
               it->second.texcoord_index, it->second.output_reg);
      MotionReportLog(reshade::log::level::info, bline);
      if (!bound_snap) {
        char mline[192];
        snprintf(mline, sizeof(mline),
                 "[DLAA] snap MISSING vs=0x%08X ps=0x%08X reason=%d",
                 vh, CurrentPsHash(cmd_list, d), snap_miss_reason);
        MotionReportLog(reshade::log::level::info, mline);
      }
    } else {
      LogThrottled(ThrottleKey("phaseB-bind", vh, it->second.prev_vp_cb_slot,
                               it->second.prev_bone_t_slot).c_str(),
                   reshade::log::level::info, 1u, 120u,
                   "[DLAA] phaseB: bind patched vs=0x%08X cb%u=%s t%u=%s tex%u o%u",
                   vh, it->second.prev_vp_cb_slot, d->prev_vp_cb ? "prevVP" : "NONE",
                   it->second.prev_bone_t_slot,
                   d->bound_real_prev_bones ? "prevBones" : "prevBones(identity)",
                   it->second.texcoord_index, it->second.output_reg);
    }
    // Read the binds back to confirm they recorded on THIS context. If the game
    // draws on a different (deferred) context, they read back NULL/OTHER and the
    // patched VS executes with an unbound t#/b# -> GPU fault (TDR).
    ID3D11ShaderResourceView* rb_srv = nullptr;
    ID3D11Buffer* rb_cb = nullptr;
    ctx->VSGetShaderResources(it->second.prev_bone_t_slot, 1u, &rb_srv);
    ctx->VSGetConstantBuffers(it->second.prev_vp_cb_slot, 1u, &rb_cb);
    LogThrottled(ThrottleKey("bind-verify", vh,
                             (uint32_t)(rb_srv == bone_srvs[0] ? 1u : (rb_srv ? 2u : 0u)),
                             (uint32_t)(rb_cb == d->prev_vp_cb ? 1u : (rb_cb ? 2u : 0u))).c_str(),
                 reshade::log::level::info, 1u, 500u,
                 "[DLAA] bind verify vs=0x%08X t%u=%s b%u=%s",
                 vh, it->second.prev_bone_t_slot,
                 (rb_srv == bone_srvs[0]) ? "OK" : (rb_srv ? "OTHER" : "NULL"),
                 it->second.prev_vp_cb_slot,
                 (rb_cb == d->prev_vp_cb) ? "OK" : (rb_cb ? "OTHER" : "NULL"));
    if (rb_srv) rb_srv->Release();
    if (rb_cb) rb_cb->Release();
  }
}

// ── Phase W: draw-time binding for patched RIGID VSs (weapons / character-
// attached objects). Mirrors MaybeBindPatchedVs but feeds a prev-World cbuffer
// (per-instance snapshot of b0's World matrix) instead of a prev-bone SRV. The
// prevVP comes from the shared addon prev_vp_cb (unjittered prev ViewProjection),
// exactly like the skinned full-MV path. Fails closed: only is_rigid patched VSs
// whose paired PS is velocity-compatible get a real prev-World capture.
static void MaybeBindPatchedRigidVs(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  uint32_t vh = CurrentVsHash(cmd_list, d);
  auto it = d->patched_vs_by_hash.find(vh);
  if (it == d->patched_vs_by_hash.end() || !it->second.is_rigid) return;
  ScopedCpuTimer cpu_site(kCpuBindRigidVs);
  if (!d->prev_vp_cb) EnsurePrevVpCb(cmd_list->get_device(), d);
  if (!EnsurePrevWorldCb(cmd_list->get_device(), d)) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!ctx) return;

  const uint32_t world_slot = it->second.prev_world_cb_slot;
  const uint32_t vp_slot = it->second.prev_vp_cb_slot;
  // Set when a real per-instance snapshot was captured this draw. Determines
  // whether the K world slots get the real prev buffers (snapshot present) or
  // the identity placeholder (never leave a patched rigid VS slot unbound).
  DeviceData::PrevWorldSnap* world_snap = nullptr;

  // Per-instance prev-World capture (gated like the skinned per-object capture):
  // only when per-object motion is on AND the paired PS consumes the velocity
  // encode (velocity-compatible G-buffer packer). The game has JUST bound this
  // frame's b0 (its World at world_cb_element) at VS slot 0.
  if (shader_injection.dlaa_per_object_motion >= 0.5f &&
      d->phasee_ps_candidates.contains(CurrentPsHash(cmd_list, d))) {
    ID3D11Buffer* b0 = nullptr;
    ctx->VSGetConstantBuffers(0u, 1u, &b0);
    ID3D11Buffer* vb0 = nullptr;
    UINT vb_stride = 0u, vb_offset = 0u;
    ctx->IAGetVertexBuffers(0u, 1u, &vb0, &vb_stride, &vb_offset);
    if (b0 && vb0) {
      const uint64_t b0k = (uint64_t)(uintptr_t)b0;
      const uint64_t vbk = (uint64_t)(uintptr_t)vb0;
      const uint64_t base = b0k ^ (vbk + 0x9e3779b97f4a7c15ull + (b0k << 6) + (b0k >> 2));
      // ── Same-mesh instance handling (no per-instance discriminator) ──
      // Same-mesh rigid instances SHARE (b0, vb0): the game reuses ONE per-object
      // _Globals cbuffer + ONE VB for every instance of a mesh, rewriting World (c44)
      // per draw. There is NO per-instance cbuffer field (the _Globals layout has
      // shared camera data c1..c42, World c44, WVP c48, material fields,
      // LightDirForChar c64) and NO bone SRV is bound on rigid draws, so no key can
      // separate the instances. The fix is temporal: keep K round-robin cur slots,
      // capture one per draw, promote all K at present, and let the patched VS pick
      // the prev whose translation is nearest its own cur World translation (GPU).
      const uint64_t key = base;
      D3D11_BUFFER_DESC b0_desc = {};
      b0->GetDesc(&b0_desc);
      world_snap = EnsurePrevWorldSnap(cmd_list->get_device(), d, key, b0_desc.ByteWidth);
      if (world_snap) {
        // Copy the WHOLE b0 via CopyResource (GPU-to-GPU, same as the bone path).
        // CopySubresourceRegion on a constant-buffer source proved unreliable here
        // (the snapshot stayed identity -> huge wrong MVs).
        const uint32_t slot = world_snap->rr % DeviceData::kRigidPrevWorldSlots;
        ++world_snap->rr;
        ctx->CopyResource(world_snap->cur_buffer[slot], b0);
        world_snap->drawn_since_last_present = true;
        world_snap->last_draw_frame = d->frame_index;
        // Staleness guard (mirrors the bone path): stale prev -> force prev = cur
        // (delta 0, camera path) instead of a multi-frame accumulated garbage delta.
        const uint64_t snap_age = world_snap->prev_capture_frame
                                      ? (d->frame_index - world_snap->prev_capture_frame)
                                      : UINT64_MAX;
        const uint64_t max_stale_age = (g_phaseb_strict_prev > 0.5f) ? 1u : 2u;
        if (g_weapon_motion_debug > 0.5f) {
          LogThrottled(ThrottleKey("report-rigid", vh, (uint32_t)key, (uint32_t)(key >> 32u)).c_str(),
                       reshade::log::level::info, 1u, 60u,
                       "[DLAA] rigid f=%u vs=0x%08X ps=0x%08X b0=0x%llX vb=0x%llX stride=%u offset=%u key=0x%llX slot=%u age=%llu staleRefresh=%d prevDraws=%u",
                       d->frame_index, vh, CurrentPsHash(cmd_list, d), (unsigned long long)b0k,
                       (unsigned long long)vbk, vb_stride, vb_offset, (unsigned long long)key,
                       slot, (unsigned long long)snap_age, (int)(snap_age > max_stale_age),
                       world_snap->prev_draws);
        }
        if (snap_age > max_stale_age)
          for (uint32_t s = 0u; s < DeviceData::kRigidPrevWorldSlots; ++s)
            ctx->CopyResource(world_snap->prev_buffer[s], world_snap->cur_buffer[s]);
        LogRigidWorldSnap(cmd_list, d, b0, vb0, world_snap->prev_buffer,
                          DeviceData::kRigidPrevWorldSlots,
                          base, key, it->second.world_cb_element);
      }
    }
    if (b0) b0->Release();
    if (vb0) vb0->Release();
  }

  if (g_weapon_motion_debug > 0.5f && !world_snap) {
    const uint32_t ph = CurrentPsHash(cmd_list, d);
    LogThrottled(ThrottleKey("report-rigid-missing", vh, ph).c_str(),
                 reshade::log::level::info, 1u, 200u,
                 "[DLAA] rigid missing f=%u vs=0x%08X ps=0x%08X perObject=%d psCandidate=%d",
                 d->frame_index, vh, ph, (int)(shader_injection.dlaa_per_object_motion >= 0.5f),
                 (int)d->phasee_ps_candidates.contains(ph));
  }

  // Save the game's current bindings at these slots BEFORE overwriting them so the
  // next draw's MaybeRestorePatchedBinds puts them back (no cbuffer leak into later
  // draws that declare those slots with a different size).
  for (uint32_t s = 0u; s < DeviceData::kRigidPrevWorldSlots; ++s) {
    ID3D11Buffer* cur_w = nullptr;
    ctx->VSGetConstantBuffers(world_slot + s, 1u, &cur_w);
    if (d->prev_world_saved_cb[s]) d->prev_world_saved_cb[s]->Release();
    d->prev_world_saved_cb[s] = cur_w;  // takes the ref
  }
  ID3D11Buffer* cur_b = nullptr;
  ctx->VSGetConstantBuffers(vp_slot, 1u, &cur_b);
  if (d->prev_vp_saved_cb) d->prev_vp_saved_cb->Release();
  d->prev_vp_saved_cb = cur_b;      // takes the ref
  d->prev_world_slot = world_slot;
  d->prev_vp_slot = vp_slot;

  // Bind all K world slots: the instance's real prev buffers when a snapshot was
  // captured this draw, else the identity placeholder at EVERY slot (an unbound
  // cbuffer slot a patched VS reads is a GPU fault/TDR).
  ID3D11Buffer* world_binds[DeviceData::kRigidPrevWorldSlots];
  for (uint32_t s = 0u; s < DeviceData::kRigidPrevWorldSlots; ++s) {
    ID3D11Buffer* cb = d->prev_world_identity_cb;
    if (world_snap && world_snap->prev_draws <= DeviceData::kRigidPrevWorldSlots && world_snap->prev_buffer[s]) {
      cb = world_snap->prev_buffer[s];
    }
    world_binds[s] = cb;
    d->last_bound_world_cb[s] = cb;
  }
  d->patched_bind_restore_pending = true;

  ctx->VSSetConstantBuffers(world_slot, DeviceData::kRigidPrevWorldSlots, world_binds);
  if (d->prev_vp_cb) {
    ID3D11Buffer* cbs[1] = {d->prev_vp_cb};
    ctx->VSSetConstantBuffers(vp_slot, 1u, cbs);
  }

  if (PhasebDbgActive() || g_weapon_motion_debug > 0.5f)
    LogThrottled(ThrottleKey("phaseW-bind", vh, world_slot, vp_slot).c_str(),
                 reshade::log::level::info, 1u, 120u,
                 "[DLAA] phaseW: bind rigid vs=0x%08X cbWorld%u..%u=%s cbVP%u=prevVP",
                 vh, world_slot, world_slot + DeviceData::kRigidPrevWorldSlots - 1u,
                 (world_snap != nullptr) ? "prevWorld" : "identity",
                 vp_slot);
}

// ── Diagnostics: log the first ~20 effect draws (PS hashes + exclusion flag).
// Tells us whether effect passes are being masked (PS in EFFECT_PS_HASHES) and
// whether the exclude toggle is 1 at draw time.
static void MaybeLogEffectDraw(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  if (shader_injection.dlaa_debug_logging < 0.5f) return;
  uint32_t vhash = CurrentVsHash(cmd_list, d);
  uint32_t phash = CurrentPsHash(cmd_list, d);
  if (!IsEffectPs(phash)) return;
  LogThrottled("effect-draw", reshade::log::level::info, 20u, 0u,
               "[DLAA] effect draw: vs=0x%08X ps=0x%08X exclude=%d rtvs=%u",
               vhash, phash, (int)(shader_injection.dlaa_exclude_effects > 0.5f), d->last_rtv_count);
}

// Per-draw jitter control: effect draws (PS in EFFECT_PS_HASHES) are excluded
// from DLAA via the mask and render as a native current-frame fallback, so they
// must NOT receive the rasterization jitter (it would just shimmer). This runs
// BEFORE renodx's injection push (our draw hook is registered first), so the
// jitter offsets the VS reads THIS draw are exactly what we set here. Regular
// geometry is restored to the frame's canonical jitter (d->jitter_x/y).
// This is PS-driven (not VS-driven) so shared VSs like 0xDFE5A75D keep jitter
// in their geometry pass and lose it only in their effect/transparent pass.
static void ApplyPerDrawJitter(reshade::api::command_list* cmd_list, DeviceData* d) {
  (void)cmd_list;
  (void)d;
  shader_injection.jitter_offset_x = 0.f;
  shader_injection.jitter_offset_y = 0.f;
}

// Global jitter: draw-time VP correction.
// Scene geometry is jittered reliably at the SOURCE (OnUpdateBufferRegion
// patches every _Globals upload), so scene draws need no draw-time write — and
// writing here could clobber the correctly-patched VP with a stale captured one
// from a different buffer. Draw-time only handles:
//   * effect draws (excluded from DLAA): revert to THIS buffer's own unjittered
//     VP so effects don't shimmer/move;
//   * untracked buffers (upload missed jitter, e.g. Map-updated): fallback write.
static DeviceData::GlobalsBufferRec* FindGlobalsRec(DeviceData* d, reshade::api::resource res);  // defined below

static void MaybeWriteGlobalsVp(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  if (shader_injection.dlaa_jitter_enabled < 0.5f) return;
  ScopedCpuTimer cpu_site(kCpuWriteGlobalsVp);
  if (!d->globals_vp_captured || !d->last_b0_buffer.handle) {
    if (shader_injection.dlaa_debug_logging > 0.5f) {
      LogThrottled("draw-skip-cap", reshade::log::level::info, 5u, 250u,
                   "[DLAA] global: draw SKIP (captured=%d last_b0=0x%llX)",
                   (int)d->globals_vp_captured, (unsigned long long)d->last_b0_buffer.handle);
    }
    return;
  }
  auto* dev = cmd_list->get_device();
  if (!dev) return;
  uint32_t vh = CurrentVsHash(cmd_list, d);
  // OPT 4/7: look the _Globals record up early and reuse the size cached at
  // upload time, so tracked buffers skip the per-draw get_resource_desc.
  auto* rec = (g_opt_depth_cache >= 0.5f || g_opt_rec_map >= 0.5f)
                  ? FindGlobalsRec(d, d->last_b0_buffer)
                  : nullptr;
  uint64_t buf_size = (rec && rec->buffer_size) ? rec->buffer_size : 0ull;
  if (buf_size == 0ull) {
    auto rd = dev->get_resource_desc(d->last_b0_buffer);
    if (rd.type != reshade::api::resource_type::buffer) return;
    buf_size = rd.buffer.size;
  }
  // ── Depth passes: keep the VP UNJITTERED so DLSS gets the game's native
  // depth. IsDepthVs(vh) identifies the known depth/shadow VSs (character draws
  // + shadow maps whose consumers compare against the unjittered projection);
  // marking depth_only makes the source patch (OnUpdateBufferRegion) let the
  // original upload stand. Color passes keep the jittered VP.
  // Depth-only (world depth) pass detection is not active: the old
  // OMGetRenderTargets check never saw a zero RTV count; fixing it is a separate
  // behaviour change.
  if (IsDepthVs(vh)) {
    MarkDepthBuffer(d, d->last_b0_buffer);
    if (shader_injection.dlaa_debug_logging > 0.5f) {
      LogThrottled("depth-vs", reshade::log::level::info, 5u, 250u,
                   "[DLAA] global: DEPTH draw vs=0x%08X buffer=0x%llX size=%llu (unjittered)",
                   vh, (unsigned long long)d->last_b0_buffer.handle,
                   (unsigned long long)buf_size);
    }
    return;  // depth pass reads the buffer's UNJITTERED VP (source patch skips it)
  }
  if (buf_size < 768ull) {
    if (shader_injection.dlaa_debug_logging > 0.5f) {
      LogThrottled("draw-skip-small", reshade::log::level::info, 20u, 250u,
                   "[DLAA] global: draw SKIP small buffer=0x%llX size=%llu vs=0x%08X",
                   (unsigned long long)d->last_b0_buffer.handle,
                   (unsigned long long)buf_size, vh);
    }
    return;
  }
  uint32_t phash = CurrentPsHash(cmd_list, d);
  bool want_jittered = !IsEffectPs(phash);
  // Scene draw on a tracked (source-patched) buffer: already jittered, leave it.
  // EXCEPT depth_only buffers: those are the character's shared b0 (marked by
  // the depth/shadow pass), whose upload the source patch left UNJITTERED — so
  // the G-buffer draw must jitter it here, or the character rasterizes unjittered
  // while the per-object velocity path subtracts jitter -> MV error -> shake.
  if (g_opt_depth_cache < 0.5f && g_opt_rec_map < 0.5f)
    rec = FindGlobalsRec(d, d->last_b0_buffer);
  if (want_jittered && rec && !rec->depth_only) return;
  // Choose the VP to write: this buffer's own unjittered VP when known (effect
  // un-jitter / depth_only G-buffer jitter), else the global captured VP
  // (jittered for untracked scene fallback, unjittered for untracked effect
  // fallback).
  // OPT 8: the write below is deterministic in (buffer content, frame jitter).
  // If this tracked buffer has not been re-uploaded since our last write in the
  // SAME jitter epoch, the exact 64 bytes are already in place — skip the driver
  // update. upload_seq is bumped by every captured _Globals upload (and by
  // Map/Unmap or Copy* into a tracked buffer), so any re-upload invalidates it.
  if (g_opt_jitter_write_skip >= 0.5f && rec &&
      rec->jitter_write_epoch == d->jitter_epoch &&
      rec->jitter_write_seq == rec->upload_seq &&
      rec->jitter_write_jittered == want_jittered) {
    if (shader_injection.dlaa_debug_logging > 0.5f) {
      LogThrottled("vp-write-skip", reshade::log::level::info, 5u, 250u,
                   "[DLAA] global: draw VP write SKIPPED (unchanged) buffer=0x%llX jittered=%d",
                   (unsigned long long)d->last_b0_buffer.handle, (int)want_jittered);
    }
    return;
  }
  std::array<float, 16> vp = rec ? rec->unjittered_vp : d->globals_unjittered_vp;
  if (want_jittered) {
    for (int i = 0; i < 4; ++i) {
      vp[i] += d->jitter_x * vp[12 + i];
      vp[4 + i] += d->jitter_y * vp[12 + i];
    }
  }
  dev->update_buffer_region(vp.data(), d->last_b0_buffer, 160ull, 64ull);
  if (rec) {
    rec->jitter_write_seq = rec->upload_seq;
    rec->jitter_write_epoch = d->jitter_epoch;
    rec->jitter_write_jittered = want_jittered;
  }
  if (shader_injection.dlaa_debug_logging > 0.5f) {
    LogThrottled("vp-write", reshade::log::level::info, 5u, 250u,
                 "[DLAA] global: draw VP write buffer=0x%llX size=%llu jittered=%d depth_only=%d ps=0x%08X",
                 (unsigned long long)d->last_b0_buffer.handle,
                 (unsigned long long)buf_size, (int)want_jittered,
                 (int)(rec && rec->depth_only), phash);
  }
}

// Phase 0 prev-pose probe (defined later; forward decl so the draw hooks call it).
static void Phase0ProbeDraw(reshade::api::command_list* cmd_list, DeviceData* d);

// Draw hooks: append the mask RT right before effect draws (the PS is
// guaranteed to be bound here, unlike at the RT-bind event).
// SCENE-3 TDR diagnostic: log the REAL output-merger state (render-target
// formats + sample counts + DSV format/samples) on every draw whose VS or PS is
// one of our patched outputs. The drawtrace only logs the tracked BIND count;
// if scene 3's char draws bind a 4th RTV at slot 3 (a game target our o3 write
// would collide with) or multisampled targets, this reveals it directly.
// Queries the NATIVE D3D11 context (the real state, not our tracking).
// Gated on DLAAPhaseBDebugLogging (isolates the Phase B / motion diagnostics
// from the general DLAA debug spam).
static void MaybeLogOmState(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (shader_injection.dlaa_phaseb_debug_logging <= 0.5f || !cmd_list || !d) return;
  const uint32_t vh = CurrentVsHash(cmd_list, d);
  const uint32_t ph = CurrentPsHash(cmd_list, d);
  const bool is_po_vs = d->patched_vs_by_hash.contains(vh);
  const bool is_phasee_candidate = d->phasee_ps_candidates.contains(ph);
  if (!is_po_vs && !is_phasee_candidate) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!ctx) return;
  ID3D11RenderTargetView* rtvs[8] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  ctx->OMGetRenderTargets(8, rtvs, &dsv);  // fills up to 8; count non-null below
  UINT count = 0;
  for (UINT i = 0u; i < 8u; ++i) if (rtvs[i]) ++count;
  char line[512];
  int pos = snprintf(line, sizeof(line), "[DLAA] OM vs=0x%08X ps=0x%08X realRtvs=%u",
                     vh, ph, count);
  for (UINT i = 0; i < 8u && i < count && pos > 0 && pos < (int)sizeof(line); ++i) {
    if (!rtvs[i]) continue;
    D3D11_RENDER_TARGET_VIEW_DESC rd = {};
    rtvs[i]->GetDesc(&rd);
    UINT samples = 1;
    ID3D11Resource* res = nullptr;
    rtvs[i]->GetResource(&res);
    if (res) {
      D3D11_RESOURCE_DIMENSION dim;
      res->GetType(&dim);
      if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC td = {};
        static_cast<ID3D11Texture2D*>(res)->GetDesc(&td);
        samples = td.SampleDesc.Count;
      }
      res->Release();
    }
    pos += snprintf(line + pos, sizeof(line) - (size_t)pos, " r%d=fmt%d ms%d",
                    (int)i, (int)rd.Format, (int)samples);
  }
  if (dsv) {
    D3D11_DEPTH_STENCIL_VIEW_DESC dd = {};
    dsv->GetDesc(&dd);
    UINT dsv_samples = 1;
    ID3D11Resource* res = nullptr;
    dsv->GetResource(&res);
    if (res) {
      D3D11_RESOURCE_DIMENSION dim;
      res->GetType(&dim);
      if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC td = {};
        static_cast<ID3D11Texture2D*>(res)->GetDesc(&td);
        dsv_samples = td.SampleDesc.Count;
      }
      res->Release();
    }
    pos += snprintf(line + pos, sizeof(line) - (size_t)pos, " dsv=fmt%d ms%d",
                    (int)dd.Format, (int)dsv_samples);
  }
  for (UINT i = 0; i < 8u && i < count; ++i) if (rtvs[i]) rtvs[i]->Release();
  if (dsv) dsv->Release();
  LogThrottled(ThrottleKeyStr("om-state", line).c_str(),
               reshade::log::level::info, 1u, 250u, "%s", line);
}

// ── Pre-ToneMap DOF resolve ──
// In Pre-ToneMap mode DLSS normally runs at the final, but the final's DOF
// blends the sharp scene with FocusBuffer, which was blurred from the RAW
// (aliased) scene before the final -> DOF aliasing. Run the DLSS eval at the
// FIRST post-scene draw that reads the scene color (the DOF downsample chain),
// before anything consumes the aliased scene: the whole DOF chain then works on
// the DLAA output. The final only re-binds the DLAA output to t0 (no second
// eval). If no such reader appears this frame, the final evaluates as before
// (fallback, no behavior change).
static bool MaybeRunDofProducerDlaa(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return false;
  if (shader_injection.dlaa_enabled < 1.5f) return false;
  if (!d->dof_scene_res.handle) return false;
  const int mode = (int)shader_injection.dlaa_hdr_inject;
  if (!(mode == 1 || (mode == 0 && d->hdr_detected))) return false;  // Pre-ToneMap only
  auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!cl) return false;
  // Post-process draws have no depth-stencil bound; mid-scene material draws do.
  ID3D11RenderTargetView* rtv0 = nullptr;
  ID3D11DepthStencilView* dsv = nullptr;
  cl->OMGetRenderTargets(1, &rtv0, &dsv);
  ID3D11Resource* rtv0_res = nullptr;
  if (rtv0) {
    rtv0->GetResource(&rtv0_res);
  }
  const bool has_rtv0 = rtv0 != nullptr;
  const bool has_dsv = dsv != nullptr;
  // The native RTV0 is the truth for scene writes: the ReShade-level view maps to
  // the original resource, while dof_scene_res holds the HDR mod's clone.
  const bool writes_scene = rtv0_res &&
      reinterpret_cast<uintptr_t>(rtv0_res) == d->dof_scene_res.handle;
  if (rtv0_res) {
    rtv0_res->Release();
  }
  if (rtv0) {
    rtv0->Release();
  }
  if (dsv) {
    dsv->Release();
  }
  if (writes_scene) {
    // Learn where the scene's last write falls between this frame's reads.
    d->dof_reads_before_last_scene_write = d->dof_scene_reads_this_frame;
    if (d->dlaa_ran_at_dof_producer) {
      d->dof_scene_written_after_dlaa = true;
      LogThrottled("dof-scene-rewritten", reshade::log::level::warning, 1u, 600u,
                   "[DLAA] scene re-written after early DLSS (draw ordering); final uses live scene this frame");
    }
    return false;
  }
  if (!has_rtv0 || has_dsv) return false;
  ID3D11ShaderResourceView* srvs[8] = {};
  cl->PSGetShaderResources(0, 8, srvs);
  uint32_t scene_slot = 0xFFFFFFFFu;
  for (UINT i = 0; i < 8u && scene_slot == 0xFFFFFFFFu; ++i) {
    if (!srvs[i]) continue;
    ID3D11Resource* res = nullptr;
    srvs[i]->GetResource(&res);
    if (res) {
      if (reinterpret_cast<uintptr_t>(res) == d->dof_scene_res.handle) scene_slot = i;
      res->Release();
    }
  }
  for (UINT i = 0; i < 8u; ++i) if (srvs[i]) srvs[i]->Release();
  const uint32_t ps = CurrentPsHash(cmd_list, d);
  if (scene_slot == 0xFFFFFFFFu) {
    // This draw does not read the full-res scene directly (e.g. a multi-pass
    // chain reading an intermediate). Name it for the next iteration.
    if (shader_injection.dlaa_debug_logging > 0.5f)
      LogThrottled("dof-producer-nosrc", reshade::log::level::info, 2u, 600u,
                   "[DLAA] DOF producer candidate ps=0x%08X does not read the scene SRV", ps);
    return false;
  }
  // Count every qualifying read for the whole frame, including reads after the
  // eval already ran: the skip count is learned from the last scene write.
  const uint32_t read_index = d->dof_scene_reads_this_frame++;
  if (d->dlaa_ran_at_dof_producer || d->dlaa_ran_this_frame) return false;
  if (read_index < d->dof_reads_to_skip) return false;
  d->dlaa_ran_at_dof_producer = RunDLAA(cmd_list, scene_slot);
  if (d->dlaa_ran_at_dof_producer) {
    d->dlaa_ran_this_frame = true;
    ++d->dlaa_diag.dof_entry;
    d->dlaa_diag.last_dof_ps = ps;
    d->dlaa_diag.last_dof_slot = scene_slot;
    d->dlaa_diag.last_deploy_entry = 3u;
    if (shader_injection.dlaa_debug_logging > 0.5f)
      LogThrottled("dof-producer-run", reshade::log::level::info, 1u, 300u,
                   "[DLAA] DOF resolve: DLSS at FocusBuffer producer ps=0x%08X sceneSlot=t%u",
                   ps, scene_slot);
  }
  return d->dlaa_ran_at_dof_producer;
}

static bool OnDrawMaskHook(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t, uint32_t) {
  auto* dev = cmd_list->get_device();
  if (!dev) return false;
  auto* d = dev->get_private_data<DeviceData>();
  if (d) {
    ScopedCpuTimer cpu_site(kCpuDrawHook);
    // OPT 5: query the current pipeline state ONCE per draw and share the VS/PS
    // hashes with all per-draw helpers (the hook never changes pipeline state,
    // so every helper sees the same hashes).
    {
      ScopedCpuTimer cpu_state(kCpuDrawState);
      if (g_opt_shared_state >= 0.5f) {
        renodx::utils::state::CommandListStateCache cache;
        d->draw_vh = renodx::utils::state::GetCurrentShaderHash(
            cmd_list, reshade::api::pipeline_stage::vertex_shader, &cache);
        d->draw_ph = renodx::utils::state::GetCurrentShaderHash(
            cmd_list, reshade::api::pipeline_stage::pixel_shader, &cache);
      }
    }
    {
      ScopedCpuTimer cpu_diag(kCpuDrawDiag);
      WatchdogStampDraw(cmd_list, d, "enter");
    }
    MaybeRestorePatchedBinds(cmd_list, d);
    {
      ScopedCpuTimer cpu_diag(kCpuDrawDiag);
      Phase0ProbeDraw(cmd_list, d);
      MaybeTraceCrashWindow(cmd_list, d);
      MaybeLogItemDraw(cmd_list, d);
      MaybeLogOmState(cmd_list, d);
    }
    ApplyPerDrawJitter(cmd_list, d);
    MaybeWriteGlobalsVp(cmd_list, d);
    {
      ScopedCpuTimer cpu_diag(kCpuDrawDiag);
      MaybeLogEffectDraw(cmd_list, d);
    }
    {
      ScopedCpuTimer cpu_mask(kCpuEffectMask);
      MaybeAppendEffectMask(cmd_list, d);
    }
    MaybeBindPatchedVs(cmd_list, d);
    MaybeBindPatchedRigidVs(cmd_list, d);
    MaybeAppendMotionRtvStrict(cmd_list, d);
    {
      ScopedCpuTimer cpu_dof(kCpuDofTrigger);
      MaybeRunDofProducerDlaa(cmd_list, d);
    }
    {
      ScopedCpuTimer cpu_diag(kCpuDrawDiag);
      WatchdogStampDraw(cmd_list, d, "done");
    }
  }
  return false;
}
static bool OnDrawMaskHookIndexed(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  auto* dev = cmd_list->get_device();
  if (!dev) return false;
  auto* d = dev->get_private_data<DeviceData>();
  if (d) {
    ScopedCpuTimer cpu_site(kCpuDrawHook);
    // OPT 5: query the current pipeline state ONCE per draw and share the VS/PS
    // hashes with all per-draw helpers (the hook never changes pipeline state,
    // so every helper sees the same hashes).
    {
      ScopedCpuTimer cpu_state(kCpuDrawState);
      if (g_opt_shared_state >= 0.5f) {
        renodx::utils::state::CommandListStateCache cache;
        d->draw_vh = renodx::utils::state::GetCurrentShaderHash(
            cmd_list, reshade::api::pipeline_stage::vertex_shader, &cache);
        d->draw_ph = renodx::utils::state::GetCurrentShaderHash(
            cmd_list, reshade::api::pipeline_stage::pixel_shader, &cache);
      }
    }
    {
      ScopedCpuTimer cpu_diag(kCpuDrawDiag);
      WatchdogStampDraw(cmd_list, d, "enter");
    }
    MaybeRestorePatchedBinds(cmd_list, d);
    {
      ScopedCpuTimer cpu_diag(kCpuDrawDiag);
      Phase0ProbeDraw(cmd_list, d);
      MaybeTraceCrashWindow(cmd_list, d);
      MaybeLogItemDraw(cmd_list, d);
      MaybeLogOmState(cmd_list, d);
    }
    ApplyPerDrawJitter(cmd_list, d);
    MaybeWriteGlobalsVp(cmd_list, d);
    {
      ScopedCpuTimer cpu_diag(kCpuDrawDiag);
      MaybeLogEffectDraw(cmd_list, d);
    }
    {
      ScopedCpuTimer cpu_mask(kCpuEffectMask);
      MaybeAppendEffectMask(cmd_list, d);
    }
    MaybeBindPatchedVs(cmd_list, d);
    MaybeBindPatchedRigidVs(cmd_list, d);
    MaybeAppendMotionRtvStrict(cmd_list, d);
    {
      ScopedCpuTimer cpu_dof(kCpuDofTrigger);
      MaybeRunDofProducerDlaa(cmd_list, d);
    }
    {
      ScopedCpuTimer cpu_diag(kCpuDrawDiag);
      WatchdogStampDraw(cmd_list, d, "done");
    }
  }
  return false;
}

// ── OPT 13 event: any game pixel-pipeline bind invalidates the Phase E twin
// binding assumption. Our own native PSSetShader calls do not fire this event,
// so the flag stays true only while the game has not rebound its PS.
static void OnBindPipelinePsTrack(reshade::api::command_list* cmd_list,
                                  reshade::api::pipeline_stage stages, reshade::api::pipeline) {
  if (g_opt_ps_twin_track < 0.5f) return;
  if (!cmd_list) return;
  auto* dev = cmd_list->get_device();
  if (!dev) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d || !d->phasee_twin_binding_intact) return;
  if ((static_cast<uint32_t>(stages) & static_cast<uint32_t>(reshade::api::pipeline_stage::pixel_shader)) == 0u) return;
  d->phasee_twin_binding_intact = false;
}

// ── OPT 10/12/14: drop cached view-derived state when a view is destroyed so
// handle reuse cannot resurrect a stale resource mapping or RT verdict. ──
static void OnDestroyResourceView(reshade::api::device* dev, reshade::api::resource_view view) {
  if (!dev || !view.handle) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d) return;
  d->view_resource_cache.erase(view.handle);
  d->non_depth_views.erase(view.handle);
  if (d->captured_depth_srv.handle == view.handle) {
    d->captured_depth_srv = {};
    ++d->dlaa_diag.capture_invalidations;
  }
  if (d->captured_color_srv.handle == view.handle) {
    d->captured_color_srv = {};
    ++d->dlaa_diag.capture_invalidations;
  }
  if (d->captured_rtv0_view == view.handle) {
    d->captured_rtv0_view = 0u;
    d->captured_rtv0_res = {};
  }
  if (d->motion_compat_valid) {
    for (auto* rtv : d->motion_compat_rtvs) {
      if (reinterpret_cast<uint64_t>(rtv) == view.handle) {
        d->motion_compat_valid = false;
        break;
      }
    }
  }
}

// ── Robustness: a destroyed resource invalidates every capture that still
// points at it, forcing a fresh capture instead of a dangling read. Scene
// transitions destroy render targets/depth/CBVs, and without this the deploy
// gate keeps "passing" on dead handles. ──
static void OnDestroyResource(reshade::api::device* dev, reshade::api::resource res) {
  if (!dev || !res.handle) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d) return;
  if (d->captured_depth_res.handle == res.handle) {
    d->captured_depth_res = {};
    d->captured_depth_srv = {};
    ++d->dlaa_diag.capture_invalidations;
  }
  if (d->captured_color_res.handle == res.handle) {
    d->captured_color_res = {};
    d->captured_color_srv = {};
    ++d->dlaa_diag.capture_invalidations;
  }
  if (d->captured_rtv0_res.handle == res.handle) {
    d->captured_rtv0_res = {};
    d->captured_rtv0_view = 0u;
    ++d->dlaa_diag.capture_invalidations;
  }
  if (d->dof_scene_res.handle == res.handle) d->dof_scene_res = {};
  if (d->dof_focus_res.handle == res.handle) d->dof_focus_res = {};
  d->bone_root_cache.erase(res.handle);
  d->bone_root_pending_map.erase(res.handle);
  d->buffer_desc_cache.erase(res.handle);
}

// ── Event: capture RTV0 (FXAA output target) ──
static void OnBindRenderTargets(
    reshade::api::command_list* cmd_list, uint32_t count,
    const reshade::api::resource_view* rtvs, reshade::api::resource_view dsv) {
  if (count < 1 || !rtvs || !rtvs[0].handle) return;
  auto* dev = cmd_list->get_device();
  if (!dev) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d) return;
  ScopedCpuTimer cpu_site(kCpuBindRenderTargets);
  // OPT 12: resolve RTV0's resource only on a view change. Views map to one
  // immutable resource; destroy_resource_view clears the cached mapping.
  if (g_opt_rt_cache >= 0.5f && d->captured_rtv0_view == rtvs[0].handle) {
    // Same view as the last bind — captured_rtv0_res is already current.
  } else {
    auto cached = d->view_resource_cache.find(rtvs[0].handle);
    if (cached != d->view_resource_cache.end()) {
      d->captured_rtv0_res.handle = cached->second;
    } else {
      d->captured_rtv0_res = dev->get_resource_from_view(rtvs[0]);
      if (d->captured_rtv0_res.handle)
        d->view_resource_cache[rtvs[0].handle] = d->captured_rtv0_res.handle;
    }
    d->captured_rtv0_view = rtvs[0].handle;
  }
  d->dlaa_diag.rtv0_capture_frame = d->frame_index;
  // Track the bound RT set for the effect-mask re-bind (skip our own echo).
  bool has_mask = false;
  bool has_motion = false;
  for (uint32_t i = 0; i < count && i < 8u; ++i)
    if (d->effect_mask_rtv.handle && rtvs[i] == d->effect_mask_rtv) has_mask = true;
  for (uint32_t i = 0; i < count && i < 8u; ++i)
    if (d->motion_rtv.handle && rtvs[i] == d->motion_rtv) has_motion = true;
  // Do not let either addon-owned RTV become the remembered game OM state.
  // A game OM bind without motion proves any previous Phase E append is gone.
  if (!has_motion) d->motion_rtv_appended = false;
  if (!has_mask && !has_motion) {
    d->last_rtv_count = std::min<uint32_t>(count, 8u);
    for (uint32_t i = 0; i < d->last_rtv_count; ++i) d->last_rtvs[i] = rtvs[i];
    d->last_dsv = dsv;
  }
}

// ── Matrix helpers (row-major 4x4) ──
static void MulMat4(const float* a, const float* b, float* out) {
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      float s = 0.f;
      for (int k = 0; k < 4; ++k) s += a[r * 4 + k] * b[k * 4 + c];
      out[r * 4 + c] = s;
    }
  }
}

// Gauss-Jordan 4x4 inverse (row-major). Returns false if singular.
static bool InvertMat4(const float* m, float* out) {
  float a[16], inv[16];
  for (int i = 0; i < 16; ++i) { a[i] = m[i]; inv[i] = (i % 5 == 0) ? 1.f : 0.f; }
  for (int col = 0; col < 4; ++col) {
    int pivot = col;
    float best = std::fabs(a[col * 4 + col]);
    for (int r = col + 1; r < 4; ++r) {
      float v = std::fabs(a[r * 4 + col]);
      if (v > best) { best = v; pivot = r; }
    }
    if (best < 1e-12f) return false;
    if (pivot != col) {
      for (int c = 0; c < 4; ++c) {
        std::swap(a[pivot * 4 + c], a[col * 4 + c]);
        std::swap(inv[pivot * 4 + c], inv[col * 4 + c]);
      }
    }
    const float d = a[col * 4 + col];
    for (int c = 0; c < 4; ++c) {
      a[col * 4 + c] /= d;
      inv[col * 4 + c] /= d;
    }
    for (int r = 0; r < 4; ++r) {
      if (r == col) continue;
      const float f = a[r * 4 + col];
      if (f == 0.f) continue;
      for (int c = 0; c < 4; ++c) {
        a[r * 4 + c] -= f * a[col * 4 + c];
        inv[r * 4 + c] -= f * inv[col * 4 + c];
      }
    }
  }
  for (int i = 0; i < 16; ++i) out[i] = inv[i];
  return true;
}

// Read the game's upload-captured camera ViewProjection:
//   prev_view_proj     = last frame's ViewProjection
//   curr_view_proj     = this frame's ViewProjection
//   curr_view_proj_inv = inverse(ViewProjection)
static bool ReadSceneMatrices(DeviceData* d) {
  if (!d) return false;
  if (!d->globals_vp_captured) {
    DlaaDiagSet(d, kDlaaReasonMatricesInvalid, "no upload VP captured");
    return false;
  }

  std::array<float, 16> view_proj = d->globals_unjittered_vp;

  float sum = 0.f;
  for (float v : view_proj) sum += v;
  if (sum == 0.f) {  // uninitialized / zeroed matrix
    DlaaDiagSet(d, kDlaaReasonMatricesInvalid, "ViewProjection is zero");
    return false;
  }

  d->prev_view_proj = d->curr_view_proj;
  d->curr_view_proj = view_proj;
  // Frame-pairing stamp: this frame's VP belongs to frame_index (now); the
  // velocity reprojection uses it as the CURRENT VP and the previous stamp's
  // VP as prevViewProj — so prev_view_proj must be exactly one frame older.
  d->prev_vp_frame = d->vp_read_frame;
  d->vp_read_frame = d->frame_index;
  // Invert the ACTUAL ViewProjection (c10) directly instead of composing the
  // game's separate ViewInverse/ProjectionInverse (c14/c18). If those stored
  // inverses don't exactly match the forward VP, every pixel gets a
  // depth-dependent reprojection error -> the static radial MV field (ghosting).
  // Inverting the real VP makes the unproject->reproject round trip exact, so a
  // static camera yields ~zero velocity on static content.
  if (!InvertMat4(view_proj.data(), d->curr_view_proj_inv.data())) {
    DlaaDiagSet(d, kDlaaReasonMatricesInvalid, "ViewProjection not invertible");
    return false;
  }
  d->matrices_valid = true;
  // Inject the current frame's ViewProjection for the VS per-object path
  // (the replaced VS consumes it on the NEXT frame as prevViewProjection).
  for (int i = 0; i < 16; ++i) shader_injection.prev_view_proj[i] = d->curr_view_proj[i];
  return true;
}

// (The former hardcoded SCENE_GEOMETRY_VS_HASHES list and IsSceneGeometryVs were
// removed: the ViewProjection now comes solely from the _Globals upload capture
// in OnUpdateBufferRegion.)

// ── Phase 0 prev-pose probe (separate DLAAPhase0Logging toggle) ──
// Logs the game's vertex-stage t0 SRV pushes — expected to be the per-character
// bone StructuredBuffer (stride 64 = float4x4). Answers the prev-pose design
// questions without the general Debug Logging spam:
//   1. Does the bone SRV arrive at VS t0? (handle, size, stride)
//   2. Which per-object VS hashes are skinned (see a bone buffer) vs World-only?
//   3. Is a single bone buffer REUSED across multiple characters / VS hashes?
//   4. Are there vertex-stage SRV pushes at binding > 0 (would conflict with
//      our planned prev-bone t1 slot)?
// Each distinct (stage, binding, VS hash, resource) combo logs once.
static void Phase0ProbeVertexSrv(reshade::api::device* dev, reshade::api::command_list* cmd_list,
                                 reshade::api::shader_stage stage,
                                 const reshade::api::descriptor_table_update& update,
                                 DeviceData* d) {
  if (shader_injection.dlaa_phase0_logging < 0.5f) return;
  if ((stage & reshade::api::shader_stage::vertex) != reshade::api::shader_stage::vertex) return;
  if (update.type != reshade::api::descriptor_type::texture_shader_resource_view) return;
  if (update.count < 1 || !update.descriptors) return;
  auto* views = static_cast<const reshade::api::resource_view*>(update.descriptors);
  if (!views[0].handle) return;

  auto* state = renodx::utils::shader::GetCurrentState(cmd_list);
  uint32_t vhash = state ? renodx::utils::shader::GetCurrentVertexShaderHash(state) : 0u;

  // Any vertex-stage SRV at binding > 0 would collide with our planned t1 slot.
  if (update.binding > 0u) {
    static std::unordered_set<uint64_t> logged;
    uint64_t key = ((uint64_t)update.binding << 32) | vhash;
    if (logged.insert(key).second) {
      char buf[160];
      snprintf(buf, sizeof(buf),
               "[P0] VS t%u SRV push (patched=%d) vs=0x%08X — would conflict with prev-bone t1",
               update.binding, (int)d->patched_vs_by_hash.contains(vhash), vhash);
      MotionReportLog(reshade::log::level::info, buf);
    }
    return;
  }

  // Binding 0: the per-draw bone StructuredBuffer (or World-only VS with no SRV).
  auto res = dev->get_resource_from_view(views[0]);
  auto rd = dev->get_resource_desc(res);
  uint64_t size = (rd.type == reshade::api::resource_type::buffer) ? rd.buffer.size : 0ull;
  uint32_t stride = (rd.type == reshade::api::resource_type::buffer) ? rd.buffer.stride : 0u;

  // Remember the most recent bone buffer for the draw-time correlation.
  d->last_bone_srv = views[0];
  d->last_bone_res = res;
  d->last_bone_size = (uint32_t)size;
  d->last_bone_stride = stride;

  // Track per patched-VS hash which bone buffer it used (0 = none seen yet).
  if (d->patched_vs_by_hash.contains(vhash)) {
    auto& seen_handle = d->p0_vs_bone_handle[vhash];
    if (seen_handle == 0u) seen_handle = res.handle;
  }

  // Distinct (vhash, bone-handle) combos can be unbounded (per-frame dynamic
  // bone buffers) — cap the total so the per-object probe can't flood the log.
  LogThrottled("p0-srv0", reshade::log::level::info, 30u, 300u,
               "[P0] VS t0 SRV push vs=0x%08X patched=%d bone=0x%llX size=%llu stride=%u",
               vhash, (int)d->patched_vs_by_hash.contains(vhash),
               (unsigned long long)res.handle, (unsigned long long)size, stride);
}

// Draw-time Phase 0 correlation: for each per-object VS draw, report which bone
// buffer (if any) was bound — tells skinned vs World-only VSs, surfaces buffer
// reuse across characters, and (NEW) reads the bound VERTEX BUFFER's BindFlags
// via the native D3D11 context so we can see whether the char meshes are
// GPU-skinned (D3D11_BIND_UNORDERED_ACCESS = 0x40). GPU-skinned vertex buffers
// are what make the Luma-style prev-vertex capture (CachedSkinVertices +
// SV_VertexID) feasible — no bone-buffer twin needed.
static void Phase0ProbeDraw(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (shader_injection.dlaa_phase0_logging < 0.5f) return;
  if (!cmd_list || !d) return;
  uint32_t vhash = CurrentVsHash(cmd_list, d);
  if (!d->patched_vs_by_hash.contains(vhash)) return;
  uint32_t phash = CurrentPsHash(cmd_list, d);

  // Skinned = a bone SRV was seen for this VS; World-only = none (no entry).
  auto it = d->p0_vs_bone_handle.find(vhash);
  uint64_t bone = (it != d->p0_vs_bone_handle.end()) ? it->second : 0ull;

  // NEW: read the bound vertex buffer (slot 0) and its BindFlags. Only valid on
  // the native immediate context.
  uint32_t vb_bind_flags = 0u;
  uint64_t vb_handle = 0ull, b0_handle = 0ull;
  {
    auto* native_ctx = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
    if (native_ctx) {
      ID3D11Buffer* vb = nullptr;
      UINT vb_stride = 0, vb_offset = 0;
      native_ctx->IAGetVertexBuffers(0, 1, &vb, &vb_stride, &vb_offset);
      if (vb) {
        D3D11_BUFFER_DESC bd = {};
        vb->GetDesc(&bd);
        vb_bind_flags = bd.BindFlags;
        vb_handle = (uint64_t)(uintptr_t)vb;
        vb->Release();
        d->p0_vs_vb_bind_flags[vhash] = bd.BindFlags;
      }
      // Per-object b0 cbuffer (World at c44) = the per-instance key's upper
      // half. Verify it is STABLE per character across frames (while the bone
      // handle rotates through the ring) and DISTINCT across characters that
      // share a VS — the premise of the draw-time snapshot key.
      ID3D11Buffer* b0 = nullptr;
      native_ctx->VSGetConstantBuffers(0, 1, &b0);
      if (b0) {
        b0_handle = (uint64_t)(uintptr_t)b0;
        b0->Release();
      }
    }
  }
  bool gpu_skinned = (vb_bind_flags & D3D11_BIND_UNORDERED_ACCESS) != 0;
  // Same hash_combine as the draw-time snapshot key in MaybeBindPatchedVs.
  uint64_t inst_key = b0_handle ^ (vb_handle + 0x9e3779b97f4a7c15ull + (b0_handle << 6) + (b0_handle >> 2));

  LogThrottled("p0-draw", reshade::log::level::info, 30u, 300u,
               "[P0] per-object draw vs=0x%08X ps=0x%08X bone=0x%llX size=%u stride=%u vbBindFlags=0x%X b0=0x%llX vb0=0x%llX instKey=0x%llX %s%s",
               vhash, phash, (unsigned long long)bone,
               d->last_bone_size, d->last_bone_stride, vb_bind_flags,
               (unsigned long long)b0_handle, (unsigned long long)vb_handle,
               (unsigned long long)inst_key,
               bone ? "skinned" : "WORLD-only (no bone SRV seen)",
               gpu_skinned ? " GPU-SKINNED(UAV)" : "");
}

// Per-frame Phase 0 summary: distinct bone buffers + vertex-buffer BindFlags
// per per-object VS. Rate-limited (every ~60 frames) so one-shot logs stand out.
static void Phase0ProbeFrameSummary(DeviceData* d) {
  if (shader_injection.dlaa_phase0_logging < 0.5f) return;
  if (!d) return;
  static uint32_t summary_counter = 0;
  if (++summary_counter % 60u != 1u) return;
  std::unordered_set<uint64_t> handles;
  uint32_t skinned = 0, world_only = 0, gpu_skinned = 0, cpu_skinned = 0;
  for (auto& [vh, h] : d->p0_vs_bone_handle) {
    if (h) { handles.insert(h); skinned++; }
    else world_only++;
  }
  for (auto& [vh, flags] : d->p0_vs_vb_bind_flags) {
    if (flags & D3D11_BIND_UNORDERED_ACCESS) gpu_skinned++;
    else cpu_skinned++;
  }
  char buf[300];
  snprintf(buf, sizeof(buf),
           "[P0] summary: per-object VSs=%zu skinned=%u world=%u distinctBoneBuffers=%zu vbUAV(gpu-skin)=%u vbNonUAV=%zu",
           d->p0_vs_bone_handle.size(), skinned, world_only, handles.size(),
           gpu_skinned, d->p0_vs_vb_bind_flags.size() - gpu_skinned);
  MotionReportLog(reshade::log::level::info, buf);
}

// ── Event: capture all needed descriptors (falcomengine-plus pattern: type → binding → hash) ──
static void OnPushDescriptorsCapture(
    reshade::api::command_list* cmd_list, reshade::api::shader_stage stage, reshade::api::pipeline_layout,
    uint32_t param_index, const reshade::api::descriptor_table_update& update) {
  auto* dev = cmd_list->get_device();
  if (!dev) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d) return;
  ScopedCpuTimer cpu_site(kCpuPushDescriptors);

  // Phase 0 prev-pose probe: log vertex-stage SRV pushes (bone buffer) under
  // the SEPARATE DLAAPhase0Logging toggle (never the general debug logging).
  Phase0ProbeVertexSrv(dev, cmd_list, stage, update, d);

  // ── SRV captures (color & depth) ──
  if (update.type == reshade::api::descriptor_type::texture_shader_resource_view) {
    auto* views = static_cast<const reshade::api::resource_view*>(update.descriptors);

    // Diagnostic: sample first 5 pushes at bindings 0-4 to locate depth
    if (shader_injection.dlaa_debug_logging > 0.5f
        && update.binding <= 4u && update.count >= 1 && views[0].handle != 0u) {
      static int diag_count[5] = {};
      if (diag_count[update.binding] < 5) {
        auto* ss = renodx::utils::shader::GetCurrentState(cmd_list);
        uint32_t hash = ss ? renodx::utils::shader::GetCurrentPixelShaderHash(ss) : 0u;
        diag_count[update.binding]++;
        char buf[128];
        snprintf(buf, sizeof(buf), "[DLAA] Diag: t%u pushed, hash=0x%08X",
                 update.binding, hash);
        MotionReportLog(reshade::log::level::info, buf);
      }
    }

    // Color: FXAA (0x96BB8CFF) or pre-FXAA composite (0xE8C7EBA2) at t0.
    // POISON GUARD (Phase 3): never accept our own NGX-output bind — RunDLAA's
    // native PSSetShaderResources(0, ngx_out) is intercepted by ReShade and
    // re-fires this hook with the FXAA draw's hash, which would overwrite the
    // captured composite with the (black) DLSS output. RunDLAA prefers the LIVE
    // t0 (PSGetShaderResources); this event capture is the fallback + feeds the
    // reprojection debug view.
    if (update.binding == 0u && update.count >= 1 && views[0].handle != 0u) {
      // OPT 10: resolve each view once. A view maps to one immutable resource;
      // the cache is erased on destroy_resource_view so handle reuse is safe.
      reshade::api::resource res = {};
      if (g_opt_color_cache >= 0.5f) {
        auto cached = d->view_resource_cache.find(views[0].handle);
        if (cached != d->view_resource_cache.end()) {
          res.handle = cached->second;
        } else {
          res = dev->get_resource_from_view(views[0]);
          if (res.handle) d->view_resource_cache[views[0].handle] = res.handle;
        }
      } else {
        res = dev->get_resource_from_view(views[0]);
      }
      bool is_ngx_out = senkiseki3::dlss::ngx.output_texture &&
          res.handle == reinterpret_cast<uintptr_t>(senkiseki3::dlss::ngx.output_texture.Get());
      if (res.handle && !is_ngx_out) {
        uint32_t hash = renodx::utils::state::GetCurrentShaderHash(
            cmd_list, reshade::api::pipeline_stage::pixel_shader);
        d->dlaa_diag.last_t0_ps_hash = hash;  // capture diagnostics
        if (hash == 0x96BB8CFFu || hash == 0xE8C7EBA2u) {
          d->captured_color_srv = views[0];
          d->captured_color_res = res;
          d->color_capture_frame = d->frame_index;
        }
      }
    }

    // Depth: full-res depth-format texture at t0 or t1. PREFER the perspective
    // depth-stencil family (D32=40, R24G8_TYPELESS=44, D24S8=45, R24_UNORM_X8=46)
    // over R32/R16 variants (41/53/54/56), which are usually LINEAR/processed depth
    // that cannot be used as clip-space Z/W (shows all-white in the Depth view).
    if ((update.binding == 0u || update.binding == 1u)
        && update.count >= 1 && views[0].handle != 0u &&
        !(g_opt_desc_cache >= 0.5f && d->non_depth_views.count(views[0].handle) != 0u)) {
      // OPT 6: a view already classified as NOT depth-format (the common case —
      // material/color textures at t0/t1) skips the two map lookups
      // (get_resource_from_view + get_resource_desc) on every repeat push of
      // the same texture. Formats never change, so this cache is persistent.
      auto res = dev->get_resource_from_view(views[0]);
      if (res.handle) {
        auto rd = dev->get_resource_desc(res);
        int fmt = (int)rd.texture.format;
        bool is_primary = (fmt == 40 || fmt == 44 || fmt == 45 || fmt == 46);
        bool is_fallback = (fmt == 41 || fmt == 53 || fmt == 54 || fmt == 56);
        if (g_opt_desc_cache >= 0.5f && !is_primary && !is_fallback)
          d->non_depth_views.insert(views[0].handle);
        if (is_primary || is_fallback) {
          // Capture diagnostics: record the last depth-family candidate and why
          // it was rejected, so a missing depth input is explainable.
          d->dlaa_diag.last_depth_fmt = fmt;
          d->dlaa_diag.last_depth_w = rd.texture.width;
          d->dlaa_diag.last_depth_h = rd.texture.height;
          d->dlaa_diag.last_depth_binding = update.binding;
          d->dlaa_diag.last_depth_reject = 0u;
          if ((float)rd.texture.width != d->swapchain_w
              || (float)rd.texture.height != d->swapchain_h) {
            d->dlaa_diag.last_depth_reject = 2u;  // dims != swapchain
          } else {
            uint32_t hash = renodx::utils::state::GetCurrentShaderHash(
                cmd_list, reshade::api::pipeline_stage::pixel_shader);
            // Depth-source scan: log each distinct full-res depth pass once (debug).
            if (shader_injection.dlaa_debug_logging > 0.5f) {
              LogThrottled("depth-push", reshade::log::level::info, 25u, 0u,
                           "[DLAA] Depth push: hash=0x%08X binding=%u fmt=%d %ux%u",
                           hash, update.binding, fmt,
                           (int)rd.texture.width, (int)rd.texture.height);
            }
            // Optional hash gate to a selected depth pass.
            bool src_match = true;
            if (shader_injection.dlaa_depth_source >= 0.5f) {
              uint32_t want = 0;
              switch ((int)shader_injection.dlaa_depth_source) {
                case 1: want = 0x0E83E74Eu; break;
                case 2: want = 0x55D61207u; break;
                case 3: want = 0x322E20D4u; break;
                default: want = 0u; break;
              }
              src_match = (want == 0u) || (hash == want);
            }
            // Prefer perspective depth; only use a linear/processed one if no
            // perspective depth has been captured this frame.
            if (!src_match) {
              d->dlaa_diag.last_depth_reject = 3u;  // depth-source-gate
            } else if (!is_primary && d->depth_primary_captured) {
              d->dlaa_diag.last_depth_reject = 4u;  // linear fallback already used
            } else {
              d->captured_depth_srv = views[0];
              d->captured_depth_res = res;
              d->viewport_w = (float)rd.texture.width;
              d->viewport_h = (float)rd.texture.height;
              d->depth_source_hash = hash;
              // Frame-pairing stamp: which frame this depth was captured on + the
              // resource identity. The velocity reprojection unprojects this depth
              // with curr VP and reprojects with prev VP — if the depth is from a
              // different frame than those matrices, the MV error scales with the
              // per-frame displacement (bad at 30 FPS, invisible at 170 FPS).
              d->depth_capture_frame = d->frame_index;
              d->depth_capture_res_handle = res.handle;
              if (is_primary) d->depth_primary_captured = true;
            }
          }
        }
      }
    }
  }

  // ── b0 tracking (vertex stage) ──
  // The game's camera _Globals is bound at vertex b0. The ViewProjection itself
  // comes from the upload capture (OnUpdateBufferRegion); this only tracks the
  // last-bound buffer for the draw-time jitter write and diagnostics.
  if (update.type == reshade::api::descriptor_type::constant_buffer) {
    if (update.binding == 0u && update.count >= 1 &&
        (stage & reshade::api::shader_stage::vertex) == reshade::api::shader_stage::vertex) {
      auto* cbv = static_cast<const reshade::api::buffer_range*>(update.descriptors);
      if (cbv->buffer.handle) {
        d->last_b0_buffer = cbv->buffer;
        const bool tracked_globals =
            d->globals_rec_index.find(cbv->buffer.handle) != d->globals_rec_index.end();
        d->dlaa_diag.last_b0_vs_hash =
            renodx::utils::state::GetCurrentShaderHash(
                cmd_list, reshade::api::pipeline_stage::vertex_shader);
        d->dlaa_diag.last_b0_vs_tracked = tracked_globals;
        if (shader_injection.dlaa_debug_logging > 0.5f) {
          auto brd = dev->get_resource_desc(cbv->buffer);
          LogThrottled("b0-vs-bind", reshade::log::level::info, 5u, 250u,
                       "[DLAA] global: b0 VS bind buffer=0x%llX size=%llu tracked=%d",
                       (unsigned long long)cbv->buffer.handle,
                       (unsigned long long)(brd.type == reshade::api::resource_type::buffer ? brd.buffer.size : 0ull),
                       (int)tracked_globals);
        }
      }
    }
  }
}

// ── Global jitter: capture the game's unjittered ViewProjection ──
// When Jitter Method = Global, the addon jitters the SHARED scene.ViewProjection
// (b0 _Globals, c10 = bytes 160..208) instead of each replaced VS. The game
// re-uploads the full unjittered _Globals per object, so we read-only capture
// the unjittered VP here (before the upload lands) and re-issue the upload with
// the jittered VP. This works for EVERY scene VS permutation.
static DeviceData::GlobalsBufferRec* FindGlobalsRec(DeviceData* d, reshade::api::resource res) {
  // OPT 4/7: index-map lookup (handle -> vector index) instead of a linear scan
  // over up to 128 records. The index is always maintained on push_back, so the
  // map path is exact (records are never erased, indices stay valid).
  if (g_opt_rec_map >= 0.5f || g_opt_depth_cache >= 0.5f) {
    auto it = d->globals_rec_index.find(res.handle);
    if (it == d->globals_rec_index.end()) return nullptr;
    return &d->globals_recs[it->second];
  }
  for (auto& rec : d->globals_recs)
    if (rec.res.handle == res.handle) return &rec;
  return nullptr;
}

static const DeviceData::BufferDescInfo* GetBufferDescInfo(reshade::api::device* dev, DeviceData* d,
                                                           reshade::api::resource res) {
  const auto it = d->buffer_desc_cache.find(res.handle);
  if (it != d->buffer_desc_cache.end()) return &it->second;
  const reshade::api::resource_desc desc = dev->get_resource_desc(res);
  DeviceData::BufferDescInfo info = {};
  if (desc.type == reshade::api::resource_type::buffer) {
    info.is_buffer = true;
    info.stride = desc.buffer.stride;
    info.size = desc.buffer.size;
  }
  return &d->buffer_desc_cache.emplace(res.handle, info).first->second;
}

static bool OnUpdateBufferRegion(reshade::api::device* dev, const void* data,
                                 reshade::api::resource dest, uint64_t dest_offset, uint64_t size) {
  auto* d = dev ? dev->get_private_data<DeviceData>() : nullptr;
  // Recursion guard: our own re-issued upload below must land unchanged.
  if (d && d->in_own_upload) return false;
  ScopedCpuTimer cpu_site(kCpuUpdateBufferRegion);
  // The bone path and the jitter path both need the destination desc; look it up once.
  const DeviceData::BufferDescInfo* upload_info = nullptr;
  // Bone buffers: keep the CPU copy of the root transform that the draw-time
  // GPU snapshot copies, and drop it when a partial upload rewrites those bytes.
  if (d && data && dest.handle && dest_offset < 64ull) {
    ScopedCpuTimer cpu_bone(kCpuBufBone);
    if (dest_offset > 0ull) {
      d->bone_root_cache.erase(dest.handle);
    } else if (size >= 64ull) {
      if (!upload_info) upload_info = GetBufferDescInfo(dev, d, dest);
      if (upload_info->is_buffer && upload_info->stride == 64u) {
        std::array<float, 16> root;
        memcpy(root.data(), data, 64u);
        bool root_finite = true;
        for (uint32_t i = 0u; i < 16u; ++i) {
          if (!std::isfinite(root[i])) {
            root_finite = false;
            break;
          }
        }
        if (root_finite) {
          d->bone_root_cache[dest.handle] = root;
        } else {
          d->bone_root_cache.erase(dest.handle);
        }
      }
    }
  }
  // OPT 8: ANY upload to a tracked _Globals buffer invalidates the draw-time
  // jitter-write skip for it. This also covers partial/offset uploads that the
  // VP-capture filters below ignore but which can still touch the VP region.
  // The record found here is reused by the upload capture below (one lookup).
  DeviceData::GlobalsBufferRec* rec = nullptr;
  if (d && dest.handle &&
      (g_opt_jitter_write_skip >= 0.5f || g_opt_rec_map >= 0.5f || g_opt_depth_cache >= 0.5f)) {
    auto rec_it = d->globals_rec_index.find(dest.handle);
    if (rec_it != d->globals_rec_index.end()) {
      if (g_opt_jitter_write_skip >= 0.5f) {
        ++d->globals_recs[rec_it->second].upload_seq;
      }
      if (g_opt_rec_map >= 0.5f || g_opt_depth_cache >= 0.5f) {
        rec = &d->globals_recs[rec_it->second];
      }
    }
  }
  // ── PROBE: log the first few large-buffer uploads (before any gates) so we
  // can see whether the game uploads b0 via UpdateSubresource and with what
  // offsets/sizes. ──
  if (dev && dest.handle && shader_injection.dlaa_debug_logging > 0.5f) {
    auto prd = dev->get_resource_desc(dest);
    if (prd.type == reshade::api::resource_type::buffer && prd.buffer.size >= 768ull) {
      LogThrottled("probe-upd", reshade::log::level::info, 10u, 0u,
                   "[DLAA] probe: upd buffer=0x%llX bufsize=%llu off=%llu len=%llu method=%d",
                   (unsigned long long)dest.handle, (unsigned long long)prd.buffer.size,
                   (unsigned long long)dest_offset, (unsigned long long)size,
                   1);
    }
  }
  if (!dev || !data || !dest.handle) return false;
  if (!d) return false;
  // Must reach the VP region (c10, bytes 160..208) — excludes small
  // post/shadow cbuffers and our own 64-byte VP writes (size < 208).
  if (dest_offset > 160ull || size < 208ull) return false;
  if (!upload_info) upload_info = GetBufferDescInfo(dev, d, dest);
  const auto& rd = *upload_info;
  if (!rd.is_buffer || rd.size < 768ull) return false;
  // Full-buffer (null-box) updates report UINT64_MAX: clamp to the buffer size.
  if (size == UINT64_MAX) size = rd.size;
  if (size < 208ull) return false;
  // Sanity: reject an empty/zero matrix. NOTE: D3D perspective projections have
  // m33 == 0, so we must NOT require m33 != 0 — that rejected every VP.
  const float* vp0 = reinterpret_cast<const float*>(
      static_cast<const uint8_t*>(data) + (size_t)(160ull - dest_offset));
  float vp_acc = 0.f;
  for (int i = 0; i < 16; ++i) vp_acc += std::fabs(vp0[i]);
  if (vp_acc < 1e-3f) return false;
  // Save the game's UNJITTERED ViewProjection for the velocity compute.
  memcpy(d->globals_unjittered_vp.data(), vp0, 64);
  d->globals_vp_captured = true;
  d->vp_cbv_handle = dest.handle;  // diag: buffer the VP was captured from
  // Per-buffer record: this buffer's own unjittered VP (used by the draw-time
  // effect un-jitter so we never write a stale VP from another buffer).
  // With OPT 4/7 the early OPT 8 lookup already resolved this handle; the
  // linear-scan path is only used when both are off (records are never erased,
  // so a found index stays valid across pushes).
  if (g_opt_rec_map < 0.5f && g_opt_depth_cache < 0.5f) {
    rec = FindGlobalsRec(d, dest);
  }
  if (!rec) {
    if (d->globals_recs.size() < 128) {
      d->globals_recs.push_back({});
      d->globals_recs.back().res = dest;
      d->globals_recs.back().unjittered_vp = d->globals_unjittered_vp;
      d->globals_recs.back().buffer_size = rd.size;
      d->globals_recs.back().upload_seq = 1u;  // OPT 8: first observed upload
      d->globals_rec_index[dest.handle] = (uint32_t)(d->globals_recs.size() - 1u);
    }
  } else {
    rec->unjittered_vp = d->globals_unjittered_vp;
    rec->buffer_size = rd.size;
    ++rec->upload_seq;  // OPT 8: invalidate any pending draw-time jitter write
  }
  // ── Character depth/shadow pass buffers: keep VP UNJITTERED ──
  // The depth VSs (DEPTH_VS_HASHES) write the character's depth into the main
  // depth buffer via scene.ViewProjection. Its shadow consumer compares against
  // the UNJITTERED projection, so jittering c10 here made the character shadow
  // move/shake (per-VS mode leaves it unjittered and shadows are stable). The
  // buffer is marked at draw time (MarkDepthBuffer); capture the unjittered VP
  // but let the game's original upload stand unchanged.
  if (rec && rec->depth_only) {
    if (shader_injection.dlaa_debug_logging > 0.5f) {
      LogThrottled("depth-unjit", reshade::log::level::info, 5u, 250u,
                   "[DLAA] global: depth buffer unjittered buffer=0x%llX size=%llu",
                   (unsigned long long)dest.handle, (unsigned long long)rd.size);
    }
    return false;  // let the game's original (unjittered) upload proceed
  }
  // Jitter disabled: the VP capture above is all the velocity compute needs;
  // there is no jittered re-upload to issue, so let the original upload stand.
  if (shader_injection.dlaa_jitter_enabled < 0.5f) return false;
  ++d->globals_patch_count;
  // ── SOURCE-LEVEL PATCH (reliable jitter) ──
  // We are on the immediate context right before the game's UpdateSubresource
  // lands. Copy the game's data, jitter the VP region, then BLOCK the original
  // upload and re-issue ours. The buffer now permanently contains the jittered
  // VP from the moment of upload — no dependency on draw-time writes, buffer
  // bind order, or UpdateSubresource-on-bound-buffer behavior. World (c44+) and
  // every other per-object field are copied verbatim.
  if (size > 2048ull) return false;  // _Globals are 848-1376B; skip anything larger
  {
    ScopedCpuTimer cpu_jitter(kCpuBufJitter);
    uint8_t patched[2048];
    memcpy(patched, data, (size_t)size);
    float* vpd = reinterpret_cast<float*>(patched + (size_t)(160ull - dest_offset));
    const float jx = d->jitter_x, jy = d->jitter_y;
    for (int i = 0; i < 4; ++i) {
      vpd[i] += jx * vpd[12 + i];
      vpd[4 + i] += jy * vpd[12 + i];
    }
    if (shader_injection.dlaa_debug_logging > 0.5f) {
      LogThrottled("source-patch", reshade::log::level::info, 5u, 1000u,
                   "[DLAA] global: SOURCE PATCH buffer=0x%llX size=%llu jx=%.4f jy=%.4f",
                   (unsigned long long)dest.handle, (unsigned long long)size, jx, jy);
    }
    d->in_own_upload = true;
    if (d->native_immediate_ctx != nullptr) {
      const D3D11_BOX box = {static_cast<UINT>(dest_offset), 0, 0,
                             static_cast<UINT>(dest_offset + size), 1, 1};
      d->native_immediate_ctx->UpdateSubresource(
          reinterpret_cast<ID3D11Resource*>(dest.handle), 0, dest_offset != 0ull ? &box : nullptr,
          patched, static_cast<UINT>(size), 0);
    } else {
      dev->update_buffer_region(patched, dest, dest_offset, size);
    }
    d->in_own_upload = false;
  }
  return true;  // block the game's original (unjittered) upload
}

// OPT 8: invalidate the draw-time jitter-write skip for a tracked _Globals
// buffer whose contents may have been rewritten through a path other than the
// hooked update_buffer_region (Map/Unmap, CopyResource, CopySubresourceRegion).
// Also drops the bone-root CPU copy on any GPU write, regardless of OPT 8.
static void InvalidateTrackedGlobalsUpload(reshade::api::device* dev, reshade::api::resource dest) {
  if (!dev || !dest.handle) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d) return;
  // A GPU write into a cached bone buffer makes its CPU root copy stale.
  d->bone_root_cache.erase(dest.handle);
  if (g_opt_jitter_write_skip < 0.5f || !d->globals_vp_captured) return;
  auto it = d->globals_rec_index.find(dest.handle);
  if (it != d->globals_rec_index.end()) ++d->globals_recs[it->second].upload_seq;
}

static bool OnCopyBufferRegionInvalidate(reshade::api::command_list* cmd_list,
                                         reshade::api::resource, uint64_t,
                                         reshade::api::resource dest, uint64_t, uint64_t) {
  if (cmd_list) InvalidateTrackedGlobalsUpload(cmd_list->get_device(), dest);
  return false;  // never block the game's copy
}

static bool OnCopyResourceInvalidate(reshade::api::command_list* cmd_list, reshade::api::resource,
                                     reshade::api::resource dest) {
  if (cmd_list) InvalidateTrackedGlobalsUpload(cmd_list->get_device(), dest);
  return false;  // never block the game's copy
}

// ── PROBE: log the first few large-buffer Map calls. If the game uploads b0 via
// Map/Unmap instead of UpdateSubresource, update_buffer_region never fires and
// we need Map-based interception instead. ──
static void OnMapBufferRegionProbe(reshade::api::device* dev, reshade::api::resource res,
                                   uint64_t offset, uint64_t size, reshade::api::map_access access,
                                   void** data) {
  if (!dev || !res.handle || !data) return;
  // OPT 8: a Map/Unmap upload of a tracked _Globals buffer invalidates its
  // upload_seq so the next draw re-writes the jittered VP even though
  // update_buffer_region did not observe this write path.
  if (g_opt_jitter_write_skip >= 0.5f && shader_injection.dlaa_jitter_enabled >= 0.5f)
    InvalidateTrackedGlobalsUpload(dev, res);
  if (access == reshade::api::map_access::write_only ||
      access == reshade::api::map_access::write_discard ||
      access == reshade::api::map_access::read_write) {
    auto* d = dev->get_private_data<DeviceData>();
    if (d) {
      const auto* map_desc = GetBufferDescInfo(dev, d, res);
      if (map_desc->is_buffer && map_desc->stride == 64u && *data) {
        d->bone_root_pending_map[res.handle] = *data;
      }
    }
  }
  if (shader_injection.dlaa_debug_logging < 0.5f) return;
  auto rd = dev->get_resource_desc(res);
  if (rd.type != reshade::api::resource_type::buffer || rd.buffer.size < 768ull) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (d) ++d->globals_map_count;
  LogThrottled("probe-map", reshade::log::level::info, 10u, 250u,
               "[DLAA] probe: map buffer=0x%llX bufsize=%llu off=%llu len=%llu",
               (unsigned long long)res.handle, (unsigned long long)rd.buffer.size,
               (unsigned long long)offset, (unsigned long long)size);
}

// ReShade fires this before the real Unmap, so the Map pointer is still valid:
// read the game's uploaded root transform out of it.
static void OnUnmapBufferRegion(reshade::api::device* dev, reshade::api::resource res) {
  if (!dev || !res.handle) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d) return;
  auto it = d->bone_root_pending_map.find(res.handle);
  if (it == d->bone_root_pending_map.end()) return;
  void* mapped = it->second;
  d->bone_root_pending_map.erase(it);
  if (!mapped) return;
  std::array<float, 16> root;
  memcpy(root.data(), mapped, 64u);
  for (uint32_t i = 0u; i < 16u; ++i) {
    if (!std::isfinite(root[i])) {
      d->bone_root_cache.erase(res.handle);
      return;
    }
  }
  d->bone_root_cache[res.handle] = root;
}

// ── Jitter update ──
static void UpdateJitter(DeviceData* d) {
  if (!d) return;
  float jx = 0.f, jy = 0.f;
  if (shader_injection.dlaa_jitter_enabled >= 0.5f) {
    const uint32_t n = (d->frame_index % kJitterPhaseCount) + 1u;
    jx = (Halton(n, 2u) - 0.5f) * 2.f / d->viewport_w;
    jy = (Halton(n, 3u) - 0.5f) * 2.f / d->viewport_h;
  }
  d->jitter_x = jx;
  d->jitter_y = jy;
  d->report_jitter_x = jx;
  d->report_jitter_y = jy;
  ++d->jitter_epoch;  // OPT 8: new presented frame -> draw-time jitter writes must re-run
  // The shared ViewProjection patch is the only jitter source.
  shader_injection.jitter_offset_x = 0.f;
  shader_injection.jitter_offset_y = 0.f;
}

// The addon patches the shared scene.ViewProjection (b0 _Globals, c10 = bytes
// 160..208) in place at bind time (row0 += jx*row3, row1 += jy*row3). Every
// scene object jitters regardless of VS hash. The unjittered VP is captured
// from the game's upload so velocity stays jitter-free, and effect draws get
// the unjittered VP.
// The old shared-PROXY approach is unworkable: replacing b0 with one proxy gives
// every object the first object's World matrix (b0 is per-object, World at c44);
// per-draw readbacks also killed performance. The global method only writes the
// VP region (bytes 160..208) into the game's own buffer — World is untouched.

// ── Velocity push constants ──
// Push constants (b13, 56 floats = 14 float4s) matching motion_velocity.cs_5_0.hlsl:
//   c[0..15] = prevViewProj, c[16..31] = curViewProjInv,
//   c[32..35] = params0 (vp_w, vp_h, velocity_scale, debug_view),
//   c[36..39] = params1 (jitter_x, jitter_y, per_object_motion, zero_mv),
//   c[40..43] = params2 (mv_threshold, reserved, mv_mode, exclude_effects),
//   c[44..47] = params3 (mv_threshold_object, reserved, reserved, reserved),
//   c[48..51] = params4 (reserved, reserved, full_mv_mode, global_jitter),
//   c[52..55] = params5 (static_camera_shortcircuit, object_delta_direct, max_vp_delta, unused)
static std::array<float, 60> BuildVelocityPC(DeviceData* d) {
  std::array<float, 60> c = {};
  if (!d) return c;
  memcpy(&c[0],  d->prev_view_proj.data(), 64);
  memcpy(&c[16], d->curr_view_proj_inv.data(), 64);
  c[32] = d->viewport_w;  c[33] = d->viewport_h;
  c[34] = shader_injection.dlaa_velocity_scale;
  c[35] = shader_injection.dlaa_debug_view;
  c[36] = d->jitter_x;    c[37] = d->jitter_y;
  c[38] = shader_injection.dlaa_per_object_motion;
  c[39] = shader_injection.dlaa_zero_mv;
  c[40] = shader_injection.dlaa_mv_threshold;
  c[41] = 0.f;
  c[42] = g_phase_mv_comp;
  c[43] = shader_injection.dlaa_exclude_effects;  // params2.w — mask effects out of DLAA
  c[44] = g_phase_mv_threshold_object;            // params3.x — per-object deadband + final MV threshold
  c[45] = d->prev_jitter_x;                       // params3.y — previous frame's jitter X (NDC)
  c[46] = d->prev_jitter_y;                       // params3.z — previous frame's jitter Y (NDC)
  c[47] = 0.f;
  c[48] = g_phase_object_depth_eps;              // params4.x — object-depth visibility epsilon (clip-z)
  c[49] = g_phase_object_depth_test;             // params4.y — object-depth visibility test toggle
  c[50] = g_phaseb_vel_full_mv;                    // params4.z — full-MV encode (VS delta = complete motion)
  c[51] = 1.f;  // params4.w — Global jitter: remove J_current from the full-MV carrier
  // params5 — root-cause fixes (live toggles, tested separately):
  c[52] = g_phase_static_camera_shortcircuit;   // params5.x — skip depth reprojection when VP unchanged
  c[53] = g_phase_object_delta_direct;          // params5.y — use exact per-object delta directly
  {
    // params5.z — max |prevVP - curVP| over all 16 elements: < 1e-4 => the
    // camera did not move this frame (the short-circuit is then exact).
    float vp_delta = 0.f;
    for (int i = 0; i < 16; ++i) {
      const float diff = std::fabs(d->curr_view_proj[i] - d->prev_view_proj[i]);
      if (diff > vp_delta) vp_delta = diff;
    }
    c[54] = vp_delta;
  }
  c[55] = g_phasee_enabled >= 0.5f ? 1.f : 0.f; // params5.w — dedicated carrier source
  // params6 — depth-reprojection consistency (A+C):
  c[56] = g_phase_depth_consistency;
  c[57] = g_phase_depth_consistency_eps;
  c[58] = g_phase_depth_consistency_soft;
  c[59] = d->prev_depth_valid ? 1.f : 0.f;
  return c;
}

// ── DLAA dispatch ──
static bool HdrFinalPathActive(reshade::api::command_list* cmd_list);  // defined below

// Bind the NGX output as an SRV at `slot` so the current draw consumes the
// DLAA-resolved image. Used by RunDLAA (after the eval) and by the Pre-ToneMap
// DOF path (bind-only at the final when the eval already ran at the producer).
static bool BindDlaaOutputSrv(ID3D11DeviceContext* cl, uint32_t slot) {
  if (!cl || !senkiseki3::dlss::ngx.output_texture || !senkiseki3::dlss::ngx.device)
    return false;
  D3D11_TEXTURE2D_DESC ngx_desc = {};
  senkiseki3::dlss::ngx.output_texture->GetDesc(&ngx_desc);
  D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
  srvd.Format = ngx_desc.Format;
  srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srvd.Texture2D.MipLevels = 1;
  ID3D11ShaderResourceView* srv = nullptr;
  senkiseki3::dlss::ngx.device->CreateShaderResourceView(
      senkiseki3::dlss::ngx.output_texture.Get(), &srvd, &srv);
  if (!srv) return false;
  cl->PSSetShaderResources(slot, 1, &srv);
  srv->Release();
  return true;
}

static bool RunDLAA(reshade::api::command_list* cmd_list, uint32_t color_slot) {
  auto* dev = cmd_list->get_device();
  if (!dev) return false;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d) return false;
  ScopedCpuTimer cpu_site(kCpuRunDlaa);
  d->dlaa_diag.run_calls++;
  DlaaDiagOk(d);

  if (!d->captured_depth_srv.handle || !d->globals_vp_captured || !d->captured_color_srv.handle) {
    if (!d->captured_depth_srv.handle)
      DlaaDiagSet(d, kDlaaReasonMissingDepthSrv,
                  "no full-res depth SRV captured (lastCand fmt=%d %ux%u b=%u reject=%s)",
                  d->dlaa_diag.last_depth_fmt, d->dlaa_diag.last_depth_w,
                  d->dlaa_diag.last_depth_h, d->dlaa_diag.last_depth_binding,
                  DlaaDepthRejectName(d->dlaa_diag.last_depth_reject));
    else if (!d->globals_vp_captured)
      DlaaDiagSet(d, kDlaaReasonMissingVpSource,
                  "no _Globals upload VP captured (lastVs=0x%08X tracked=%d)",
                  d->dlaa_diag.last_b0_vs_hash, (int)d->dlaa_diag.last_b0_vs_tracked);
    else
      DlaaDiagSet(d, kDlaaReasonMissingColorSrv,
                  "no composite/FXAA t0 color captured (lastT0Ps=0x%08X)",
                  d->dlaa_diag.last_t0_ps_hash);
    // Unconditional: the first occurrence must always be in the log.
    LogThrottled("dlaa-missing-input", reshade::log::level::warning, 1u, 60u,
                 "[DLAA] deploy blocked: %s — %s",
                 DlaaReasonName(d->dlaa_diag.reason), d->dlaa_diag.detail);
    return false;
  }

  uint32_t w = (uint32_t)d->viewport_w, h = (uint32_t)d->viewport_h;
  if (w < 64u) w = 64u; if (h < 64u) h = 64u;

  // Motion-vector texture format (A/B): r16g16_float (default) or r32g32_float.
  // Recreated on toggle change so the switch is instant mid-session.
  const auto vel_fmt = (shader_injection.dlaa_velocity_format > 0.5f)
                           ? reshade::api::format::r32g32_float
                           : reshade::api::format::r16g16_float;
  if (d->velocity_texture.handle && d->velocity_format != vel_fmt) {
    if (d->tagged_provider) {
      (void)renodx::utils::dlss::debug::PublishTaggedResources(*d->tagged_provider, {});
    }
    if (shader_injection.dlaa_debug_logging > 0.5f)
      MotionReportLog(reshade::log::level::info, "[DLAA] Velocity format change: recreating MV texture");
    if (d->velocity_srv.handle) dev->destroy_resource_view(d->velocity_srv);
    if (d->velocity_uav.handle) dev->destroy_resource_view(d->velocity_uav);
    dev->destroy_resource(d->velocity_texture);
    d->velocity_texture = {}; d->velocity_srv = {}; d->velocity_uav = {};
    d->velocity_format = {}; d->resources_created = false;
    if (d->dbg_vel_srv) { d->dbg_vel_srv->Release(); d->dbg_vel_srv = nullptr; }
    if (d->dof_velocity_srv) { d->dof_velocity_srv->Release(); d->dof_velocity_srv = nullptr; }
  }
  if (!d->velocity_texture.handle) {
    reshade::api::resource_desc rd = {};
    rd.type = reshade::api::resource_type::texture_2d;
    rd.texture = {w, h, 1, 1, vel_fmt, 1};
    rd.heap = reshade::api::memory_heap::gpu_only;
    rd.usage = reshade::api::resource_usage::shader_resource | reshade::api::resource_usage::unordered_access;
    dev->create_resource(rd, nullptr, reshade::api::resource_usage::shader_resource, &d->velocity_texture);
    reshade::api::resource_view_desc vd(reshade::api::resource_view_type::texture_2d, vel_fmt, 0,1,0,1);
    dev->create_resource_view(d->velocity_texture, reshade::api::resource_usage::shader_resource, vd, &d->velocity_srv);
    dev->create_resource_view(d->velocity_texture, reshade::api::resource_usage::unordered_access, vd, &d->velocity_uav);
    d->velocity_format = vel_fmt;
    d->resources_created = true;
    if (shader_injection.dlaa_debug_logging > 0.5f)
      LogThrottled("vel-created", reshade::log::level::info, 1u, 100u,
                   "[DLAA] Velocity texture created: %ux%u fmt=%d", w, h, (int)vel_fmt);
  }

  if (!d->velocity_pipeline.handle && !CreateVelocityPipeline(dev, d)) {
    // Unconditional (not debug-gated): a crash log must always show why the
    // velocity dispatch didn't run.
    DlaaDiagSet(d, kDlaaReasonVelPipelineFailed, "CreateVelocityPipeline failed");
    LogThrottled("vel-pipe-fail", reshade::log::level::warning, 3u, 60u,
                 "[DLAA] veloc: pipeline create FAILED");
    return false;
  }

  // Effect mask (r16g16_float) for the DLAA opt-out of particles/effects.
  if (!EnsureEffectMask(dev, d, w, h)) {
    DlaaDiagSet(d, kDlaaReasonEffectMaskFailed, "effect mask %ux%u create failed", w, h);
    LogThrottled("dlaa-effect-mask-fail", reshade::log::level::warning, 1u, 60u,
                 "[DLAA] deploy blocked: effect mask create failed (%ux%u)", w, h);
    return false;
  }
  // Per-object motion target (32-bit float) for character MVs.
  if (!EnsureMotionTarget(dev, d, w, h)) {
    DlaaDiagSet(d, kDlaaReasonMotionTargetFailed, "motion target %ux%u create failed", w, h);
    LogThrottled("dlaa-motion-target-fail", reshade::log::level::warning, 1u, 60u,
                 "[DLAA] deploy blocked: motion target create failed (%ux%u)", w, h);
    return false;
  }
  if (!EnsurePrevDepthTexture(dev, d, w, h)) {
    DlaaDiagSet(d, kDlaaReasonPrevDepthFailed, "prev-depth texture %ux%u create failed", w, h);
    LogThrottled("dlaa-prev-depth-fail", reshade::log::level::warning, 1u, 60u,
                 "[DLAA] deploy blocked: prev-depth texture create failed (%ux%u)", w, h);
    return false;
  }

  const auto UA = reshade::api::resource_usage::unordered_access;
  const auto SR = reshade::api::resource_usage::shader_resource;
  const auto CS = reshade::api::shader_stage::all_compute;
  const auto AC = reshade::api::pipeline_stage::all_compute;

  // Jitter is computed ONCE PER FRAME at present time (see present handler), so the
  // composite UV shift and the NGX jitter offsets both read the SAME stored value
  // (rendered jitter == reported jitter).

  // Sync dlss.hpp globals from settings (preset & enable gates)
  // 3-way toggle: 0=Off, 1=FXAA (game luma FXAA, no DLSS), 2=DLAA.
  senkiseki3::dlss::dlss_enabled = (shader_injection.dlaa_enabled > 1.5f) ? 1.f : 0.f;
  senkiseki3::dlss::dlss_render_preset = shader_injection.dlaa_preset;
  senkiseki3::dlss::dlss_motion_vectors_jittered = 0.f;
  senkiseki3::dlss::dlss_debug_logging = shader_injection.dlaa_debug_logging;
  senkiseki3::dlss::dlss_flag_is_hdr = shader_injection.dlaa_flag_is_hdr;
  senkiseki3::dlss::dlss_flag_depth_inverted = shader_injection.dlaa_flag_depth_inverted;
  senkiseki3::dlss::dlss_flag_auto_exposure = shader_injection.dlaa_flag_auto_exposure;
  // DLSS output format (HDR: Float DLSS Output toggle). Float is required
  // whenever the HDR mod is loaded: its tonemap writes UNCLAMPED values (>1)
  // into the float post chain, and an 8-bit UNORM output would clip highlights
  // before the swapchain proxy PQ-encodes them. This applies to BOTH injection
  // points — pre-tone-map and Composite (the composite is the post-DOF HDR
  // image). Without the HDR mod, Composite keeps 8-bit UNORM so the native copy
  // into the 8-bit RTV0 matches formats.
  // NOTE: HdrFinalPathActive() refreshes d->hdr_detected on every call.
  const bool hdr_mod_loaded = HdrFinalPathActive(cmd_list) || d->hdr_detected;
  senkiseki3::dlss::dlss_output_format =
      (hdr_mod_loaded && shader_injection.dlaa_hdr_float_out > 0.5f)
          ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;

  // DLAA evaluate (only when all resources ready + NGX supported). The gate and
  // matrices status are logged UNCONDITIONALLY so a crash log always shows why
  // the velocity dispatch does or doesn't run.
  bool dlaa_ok = false;
  const bool dlss_res_ready = senkiseki3::dlss::ngx.supported
      && d->captured_color_res.handle && d->captured_rtv0_res.handle
      && d->captured_depth_res.handle;
  if (!dlss_res_ready) {
    if (senkiseki3::dlss::ngx.init_failed)
      DlaaDiagSet(d, kDlaaReasonNgxInitFailed, "NGX init failed (see earlier error)");
    else if (!senkiseki3::dlss::ngx.initialized)
      DlaaDiagSet(d, kDlaaReasonNgxInitFailed, "NGX not initialized yet");
    else if (!senkiseki3::dlss::ngx.supported)
      DlaaDiagSet(d, kDlaaReasonNgxUnsupported, "NGX reports DLAA unsupported");
    else if (!d->captured_color_res.handle)
      DlaaDiagSet(d, kDlaaReasonMissingColorSrv, "captured color resource is null");
    else if (!d->captured_rtv0_res.handle)
      DlaaDiagSet(d, kDlaaReasonMissingRtv0, "no render-target bind captured RTV0");
    else
      DlaaDiagSet(d, kDlaaReasonMissingDepthSrv, "captured depth resource is null");
    LogThrottled("vel-gate", reshade::log::level::warning, 1u, 60u,
                 "[DLAA] veloc: gate fail (ngx=%d color=%d rtv0=%d depth=%d) reason=%s",
                 (int)senkiseki3::dlss::ngx.supported,
                 d->captured_color_res.handle ? 1 : 0,
                 d->captured_rtv0_res.handle ? 1 : 0,
                 d->captured_depth_res.handle ? 1 : 0,
                 DlaaReasonName(d->dlaa_diag.reason));
  } else {
    // Camera matrices come from the upload capture (depth-projection velocity).
    auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
    ReadSceneMatrices(d);
    if (shader_injection.dlaa_debug_logging > 0.5f)
      LogThrottled("vel-mv", reshade::log::level::info, 3u, 60u,
                   "[DLAA] veloc: matrices_valid=%d", (int)d->matrices_valid);

    if (d->matrices_valid) {
      // ── Phase 3 fix: robust DLSS color source ──
      // The game's PS t0 at this FXAA draw IS the composite. Read it live so we
      // are immune to the event capture's failure modes under the HDR mod
      // (hash-0 "Pipeline not found" skip, or our own NGX-output t0 bind
      // re-firing the capture hook and poisoning captured_color).
      if (d->live_color_srv) { d->live_color_srv->Release(); d->live_color_srv = nullptr; }
      if (d->live_color_res) { d->live_color_res->Release(); d->live_color_res = nullptr; }
      ID3D11ShaderResourceView* live_t0 = nullptr;
      cl->PSGetShaderResources(color_slot, 1, &live_t0);
      if (live_t0) {
        ID3D11Resource* live_res = nullptr;
        live_t0->GetResource(&live_res);
        if (live_res) {
          D3D11_TEXTURE2D_DESC td = {};
          static_cast<ID3D11Texture2D*>(live_res)->GetDesc(&td);
          bool is_ngx_out = senkiseki3::dlss::ngx.output_texture &&
              live_res == senkiseki3::dlss::ngx.output_texture.Get();
          if (td.Width == w && td.Height == h && !is_ngx_out) {
            d->live_color_srv = live_t0; d->live_color_srv->AddRef();
            d->live_color_res = live_res; d->live_color_res->AddRef();
          }
          live_res->Release();
        }
        live_t0->Release();
      }
      // DIAG (Phase 3): confirm the actual color source handed to DLSS — live vs
      // event capture, content luma, capture staleness, and the FXAA draw's
      // resolved PS hash (0 => "Pipeline not found" capture skip).
      if (shader_injection.dlaa_debug_logging > 0.5f) {
        static int color_src_log = 0;
        if (++color_src_log % 60 == 0) {
          ID3D11Resource* diag_res = d->live_color_res
              ? d->live_color_res
              : reinterpret_cast<ID3D11Resource*>(d->captured_color_res.handle);
          LogColorSource(cmd_list, d, diag_res, d->live_color_res != nullptr);
        }
      }

      // Pass: Velocity compute
      cmd_list->bind_pipeline(AC, d->velocity_pipeline);

      // Motion-vector source for the velocity compute: the dedicated Phase E
      // motion RTV (the patched PS writes o3 there). In camera-only mode t1 is
      // never read, but the dispatch still requires a NON-NULL descriptor — bind
      // the dedicated target as a dummy.
      reshade::api::resource_view motion_src = d->motion_srv;
      // ── Velocity dispatch: null-descriptor guard + bound-state diagnostics ──
      // The first dispatch here was TDRing the GPU despite all bindings looking
      // valid. Guards: skip on a null descriptor (never dispatch on a partial
      // set), and log the exact bound state + OM (RTV/DSV) state so a repeat
      // names the bad descriptor instead of guessing.
      // The CS binds a constant buffer at b0 but never reads it (all matrices
      // come from the b13 push constants); bind the addon-owned placeholder so
      // the descriptor is always valid.
      EnsureVelocityDummyCb(dev, d);
      reshade::api::descriptor_table_update u[7] = {
        { d->velocity_tables[0], 0, 0, 1, reshade::api::descriptor_type::sampler, &d->point_sampler },
        { d->velocity_tables[1], 0, 0, 1, reshade::api::descriptor_type::constant_buffer, &d->velocity_dummy_cbv },
        { d->velocity_tables[2], 0, 0, 1, reshade::api::descriptor_type::texture_shader_resource_view, &d->captured_depth_srv },
        { d->velocity_tables[3], 0, 0, 1, reshade::api::descriptor_type::texture_shader_resource_view, &motion_src },
        { d->velocity_tables[4], 0, 0, 1, reshade::api::descriptor_type::texture_unordered_access_view, &d->velocity_uav },
        { d->velocity_tables[5], 0, 0, 1, reshade::api::descriptor_type::texture_shader_resource_view, &d->effect_mask_srv },
        { d->velocity_tables[6], 0, 0, 1, reshade::api::descriptor_type::texture_shader_resource_view, &d->prev_depth_srv },
      };
      if (!d->point_sampler.handle || !d->velocity_dummy_cbv.buffer.handle ||
          !d->captured_depth_srv.handle || !motion_src.handle ||
          !d->velocity_uav.handle || !d->effect_mask_srv.handle ||
          !d->prev_depth_srv.handle) {
        const char* missing = !d->point_sampler.handle ? "sampler"
            : !d->velocity_dummy_cbv.buffer.handle ? "b0-cbv"
            : !d->captured_depth_srv.handle ? "depth-srv"
            : !motion_src.handle ? "motion-src"
            : !d->velocity_uav.handle ? "velocity-uav"
            : !d->effect_mask_srv.handle ? "effect-mask-srv"
            : "prev-depth-srv";
        DlaaDiagSet(d, kDlaaReasonNullDescriptor, "velocity dispatch missing %s", missing);
        LogThrottled("veloc-skip", reshade::log::level::warning, 1u, 60u,
                     "[DLAA] veloc: SKIP dispatch (null descriptor: %s)", missing);
        return false;
      }
      if (shader_injection.dlaa_debug_logging > 0.5f) {
        auto vdstr = [&](reshade::api::resource_view v) {
          if (!v.handle) return std::string("null");
          auto rd = dev->get_resource_desc(dev->get_resource_from_view(v));
          char b[80];
          snprintf(b, sizeof(b), "%ux%u fmt=%d", (int)rd.texture.width,
                   (int)rd.texture.height, (int)rd.texture.format);
          return std::string(b);
        };
        ID3D11RenderTargetView* om_rtvs[8] = {};
        ID3D11DepthStencilView* om_dsv = nullptr;
      if (shader_injection.dlaa_debug_logging > 0.5f) {
        UINT om_num = 0;
        cl->OMGetRenderTargets(8, om_rtvs, &om_dsv);
        ID3D11Resource* dsv_res = nullptr;
        if (om_dsv) om_dsv->GetResource(&dsv_res);
        ID3D11Buffer* cs_cb = nullptr;
        cl->CSGetConstantBuffers(13, 1, &cs_cb);
        D3D11_BUFFER_DESC cbd = {};
        if (cs_cb) cs_cb->GetDesc(&cbd);
        LogThrottled("veloc-dispatch", reshade::log::level::info, 3u, 60u,
                     "[DLAA] veloc: dispatch %ux%u depth=%s motion=%s mask=%s out=%s "
                     "b0=0x%llX/%uB(dummy) b13=%uB omRtv=%u omDsv=%s dsvIsDepth=%d",
                     w, h, vdstr(d->captured_depth_srv).c_str(), vdstr(motion_src).c_str(),
                     vdstr(d->effect_mask_srv).c_str(), vdstr(d->velocity_uav).c_str(),
                     (unsigned long long)d->velocity_dummy_cbv.buffer.handle,
                     (unsigned)(d->velocity_dummy_cbv.size),
                     cbd.ByteWidth, om_num,
                     om_dsv ? "yes" : "no",
                     (dsv_res && dsv_res == reinterpret_cast<ID3D11Resource*>(d->captured_depth_res.handle)) ? 1 : 0);
        for (UINT i = 0; i < om_num; ++i)
          if (om_rtvs[i]) om_rtvs[i]->Release();
        if (om_dsv) om_dsv->Release();
        if (dsv_res) dsv_res->Release();
        if (cs_cb) cs_cb->Release();
      }
      }

      dev->update_descriptor_tables(7, u);

      reshade::api::descriptor_table tables[7] = {
          d->velocity_tables[0], d->velocity_tables[1], d->velocity_tables[2],
          d->velocity_tables[3], d->velocity_tables[4], d->velocity_tables[5],
          d->velocity_tables[6]};
      cmd_list->bind_descriptor_tables(CS, d->velocity_layout, 0, 7, tables);

      auto pc = BuildVelocityPC(d);
      cmd_list->push_constants(CS, d->velocity_layout, 7, 0, 60, pc.data());
      cmd_list->dispatch((w + 7) / 8, (h + 7) / 8, 1);
      cmd_list->barrier(d->velocity_texture, UA, SR);

      if (shader_injection.dlaa_debug_logging > 0.5f)
        LogThrottled("veloc-rootfix", reshade::log::level::info, 3u, 60u,
                     "[DLAA] veloc: staticCamSC=%d objDeltaDirect=%d maxVpDelta=%.6f",
                     (int)(g_phase_static_camera_shortcircuit > 0.5f),
                     (int)(g_phase_object_delta_direct > 0.5f),
                     (float)pc[54]);

      // Unbind compute UAVs (D3D11 keeps them bound across passes)
      ID3D11UnorderedAccessView* null_uavs[4] = {};
      cl->CSSetUnorderedAccessViews(0, 4, null_uavs, nullptr);
      ID3D11ShaderResourceView* null_srvs[4] = {};
      cl->CSSetShaderResources(0, 4, null_srvs);
      cl->CSSetShader(nullptr, nullptr, 0);

      // DOF depth stabilization: filter the depth along the velocity field so
      // the DOF blend's sharp/blur factor does not flip with the jitter.
      if (g_dof_stable_depth >= 0.5f && HdrFinalPathActive(cmd_list) &&
          d->captured_depth_srv.handle && d->velocity_texture.handle) {
        auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
        const bool size_changed = (d->dof_depth_w != w || d->dof_depth_h != h);
        if (nd && (size_changed || !d->dof_depth_uav[0] || !d->dof_depth_uav[1] ||
                   !d->dof_depth_srv[0] || !d->dof_depth_srv[1])) {
          if (d->tagged_provider) {
            (void)renodx::utils::dlss::debug::PublishTaggedResources(*d->tagged_provider, {});
          }
          for (uint32_t i = 0u; i < 2u; ++i) {
            if (d->dof_depth_uav[i]) { d->dof_depth_uav[i]->Release(); d->dof_depth_uav[i] = nullptr; }
            if (d->dof_depth_srv[i]) { d->dof_depth_srv[i]->Release(); d->dof_depth_srv[i] = nullptr; }
            if (d->dof_depth_tex[i]) { d->dof_depth_tex[i]->Release(); d->dof_depth_tex[i] = nullptr; }
          }
          d->dof_depth_history_valid = false;
          d->dof_depth_w = 0u;
          d->dof_depth_h = 0u;
          D3D11_TEXTURE2D_DESC td = {};
          td.Width = w;
          td.Height = h;
          td.MipLevels = 1;
          td.ArraySize = 1;
          td.Format = DXGI_FORMAT_R32_FLOAT;
          td.SampleDesc.Count = 1;
          td.Usage = D3D11_USAGE_DEFAULT;
          td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
          D3D11_SHADER_RESOURCE_VIEW_DESC svd = {};
          svd.Format = DXGI_FORMAT_R32_FLOAT;
          svd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
          svd.Texture2D.MipLevels = 1;
          D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
          uavd.Format = DXGI_FORMAT_R32_FLOAT;
          uavd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
          for (uint32_t i = 0u; i < 2u; ++i) {
            if (FAILED(nd->CreateTexture2D(&td, nullptr, &d->dof_depth_tex[i])) ||
                FAILED(nd->CreateShaderResourceView(d->dof_depth_tex[i], &svd, &d->dof_depth_srv[i])) ||
                FAILED(nd->CreateUnorderedAccessView(d->dof_depth_tex[i], &uavd, &d->dof_depth_uav[i])))
              break;
          }
          if (d->dof_depth_tex[0] && d->dof_depth_srv[0] && d->dof_depth_uav[0] &&
              d->dof_depth_tex[1] && d->dof_depth_srv[1] && d->dof_depth_uav[1]) {
            d->dof_depth_w = w;
            d->dof_depth_h = h;
          }
        }
        const uint32_t wi = d->dof_depth_write_index;
        if (nd && d->dof_depth_tex[wi] && d->dof_depth_srv[1u - wi] && d->dof_depth_uav[wi]) {
          if (!d->dof_velocity_srv) {
            D3D11_TEXTURE2D_DESC vtd = {};
            reinterpret_cast<ID3D11Texture2D*>(d->velocity_texture.handle)->GetDesc(&vtd);
            D3D11_SHADER_RESOURCE_VIEW_DESC vsvd = {};
            vsvd.Format = vtd.Format;
            vsvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            vsvd.Texture2D.MipLevels = 1;
            nd->CreateShaderResourceView(
                reinterpret_cast<ID3D11Resource*>(d->velocity_texture.handle), &vsvd, &d->dof_velocity_srv);
          }
          if (!d->dof_depth_cs) {
            nd->CreateComputeShader(__dof_depth_stabilize.data(),
                                    static_cast<SIZE_T>(__dof_depth_stabilize.size()), nullptr, &d->dof_depth_cs);
          }
          if (!d->dof_depth_sampler) {
            D3D11_SAMPLER_DESC sd = {};
            sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            nd->CreateSamplerState(&sd, &d->dof_depth_sampler);
          }
          if (!d->dof_depth_cb) {
            D3D11_BUFFER_DESC bd = {};
            bd.ByteWidth = 16;
            bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            nd->CreateBuffer(&bd, nullptr, &d->dof_depth_cb);
          }
          if (d->dof_depth_cs && d->dof_depth_sampler && d->dof_depth_cb && d->dof_velocity_srv) {
            D3D11_MAPPED_SUBRESOURCE map = {};
            if (SUCCEEDED(cl->Map(d->dof_depth_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
              float* p = static_cast<float*>(map.pData);
              p[0] = (float)w;
              p[1] = (float)h;
              p[2] = 0.9f;
              p[3] = (!d->dof_depth_history_valid || senkiseki3::dlss::ngx.reset) ? 1.f : 0.f;
              cl->Unmap(d->dof_depth_cb, 0);
            }
            ID3D11ShaderResourceView* dof_srvs[3] = {
                reinterpret_cast<ID3D11ShaderResourceView*>(d->captured_depth_srv.handle),
                d->dof_velocity_srv,
                d->dof_depth_srv[1u - wi]};
            cl->CSSetShaderResources(0, 3, dof_srvs);
            cl->CSSetSamplers(0, 1, &d->dof_depth_sampler);
            cl->CSSetConstantBuffers(0, 1, &d->dof_depth_cb);
            cl->CSSetUnorderedAccessViews(0, 1, &d->dof_depth_uav[wi], nullptr);
            cl->CSSetShader(d->dof_depth_cs, nullptr, 0);
            cl->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
            ID3D11UnorderedAccessView* null_dof_uav = nullptr;
            cl->CSSetUnorderedAccessViews(0, 1, &null_dof_uav, nullptr);
            ID3D11ShaderResourceView* null_dof_srvs[3] = {};
            cl->CSSetShaderResources(0, 3, null_dof_srvs);
            ID3D11Buffer* null_dof_cb = nullptr;
            cl->CSSetConstantBuffers(0, 1, &null_dof_cb);
            cl->CSSetShader(nullptr, nullptr, 0);
            d->dof_depth_history_valid = true;
            d->dof_depth_ready_this_frame = true;
          }
        }
      }

      auto* src = reinterpret_cast<ID3D11Resource*>(d->captured_color_res.handle);
      auto* mv  = reinterpret_cast<ID3D11Resource*>(d->velocity_texture.handle);
      auto* dep = reinterpret_cast<ID3D11Resource*>(d->captured_depth_res.handle);
      auto* ngx_out = reinterpret_cast<ID3D11Resource*>(
          senkiseki3::dlss::ngx.output_texture.Get());
      if (cl && src && mv && dep && ngx_out) {
        if (shader_injection.dlaa_debug_view >= 1.f) {
          // MV debug screen (modes: 1=HSV, 2=Arrows, 3=Magnitude, 4=Reprojection).
          // Fully native path: dispatch writes into the NGX output texture and
          // the display uses the same native SRV binding as the working DLAA path.
          if (!EnsurePrevColorTexture(dev, d, w, h)) {
            DlaaDiagSet(d, kDlaaReasonEvalFalse, "MV debug prev-color texture create failed");
            return false;
          }
          if (!EnsureDebugNative(dev, d)) {
            DlaaDiagSet(d, kDlaaReasonEvalFalse, "MV debug native setup failed");
            MotionReportLog(reshade::log::level::error,
                            "[DLAA] MV debug native setup failed");
            return false;
          }

          static int dbg_mode_log = 0;
          if (dbg_mode_log < 3 && shader_injection.dlaa_debug_logging > 0.5f) {
            dbg_mode_log++;
            char buf[96];
            snprintf(buf, sizeof(buf), "[DLAA] MV debug mode=%d scale=%.0f",
                     (int)shader_injection.dlaa_debug_view, shader_injection.dlaa_debug_scale);
            MotionReportLog(reshade::log::level::info, buf);
          }

          D3D11_MAPPED_SUBRESOURCE map = {};
          if (SUCCEEDED(cl->Map(d->dbg_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
            float* p = static_cast<float*>(map.pData);
            p[0] = shader_injection.dlaa_debug_view;
            p[1] = shader_injection.dlaa_debug_scale;
            p[2] = 0.f; p[3] = 0.f;
            cl->Unmap(d->dbg_cb, 0);
          }
          cl->CSSetConstantBuffers(13, 1, &d->dbg_cb);
          ID3D11ShaderResourceView* dbg_depth_srv =
              d->captured_depth_srv.handle
              ? reinterpret_cast<ID3D11ShaderResourceView*>(d->captured_depth_srv.handle)
              : nullptr;
          ID3D11ShaderResourceView* dbg_srvs[4] = { d->dbg_vel_srv, d->dbg_color_srv, d->dbg_prev_srv, dbg_depth_srv };
          cl->CSSetShaderResources(0, 4, dbg_srvs);
          cl->CSSetSamplers(0, 1, &d->dbg_linear_sampler);
          ID3D11UnorderedAccessView* dbg_uavs[1] = { d->dbg_out_uav };
          cl->CSSetUnorderedAccessViews(0, 1, dbg_uavs, nullptr);
          cl->CSSetShader(d->dbg_cs, nullptr, 0);
          cl->Dispatch((w + 7) / 8, (h + 7) / 8, 1);

          ID3D11UnorderedAccessView* null_uav_dbg = nullptr;
          cl->CSSetUnorderedAccessViews(0, 1, &null_uav_dbg, nullptr);
          ID3D11ShaderResourceView* null_srvs_dbg[4] = {};
          cl->CSSetShaderResources(0, 4, null_srvs_dbg);
          cl->CSSetShader(nullptr, nullptr, 0);

          // Display: native SRV of the NGX output texture -> PS t0 (proven path).
          ID3D11ShaderResourceView* dbg_srv = nullptr;
          D3D11_TEXTURE2D_DESC ngx_dvd_td = {};
          senkiseki3::dlss::ngx.output_texture->GetDesc(&ngx_dvd_td);
          D3D11_SHADER_RESOURCE_VIEW_DESC dvd = {};
          dvd.Format = ngx_dvd_td.Format;
          dvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
          dvd.Texture2D.MipLevels = 1;
          if (SUCCEEDED(senkiseki3::dlss::ngx.device->CreateShaderResourceView(
                  senkiseki3::dlss::ngx.output_texture.Get(), &dvd, &dbg_srv))) {
            cl->PSSetShaderResources(0, 1, &dbg_srv);
            dbg_srv->Release();
            dlaa_ok = true;
          } else {
            LogThrottled("mvdbg-srv-fail", reshade::log::level::warning, 1u, 120u,
                         "[DLAA] Failed to create SRV for MV debug view");
          }
        } else {
          // NGX jitter must match the rendered screen-space jitter (pixels, y-down).
          // The VS adds +JITTER_Y to clip Y (y-up), which shifts content by -JY on
          // screen Y, so the Y offset is negated here.
          float jitter_px_x = d->report_jitter_x * d->viewport_w * 0.5f;
          float jitter_px_y = -d->report_jitter_y * d->viewport_h * 0.5f;
          // Force Reset A/B: makes InReset=1 every frame (no history). Does NOT
          // recreate the feature, so it isolates temporal accumulation.
          if (shader_injection.dlaa_force_reset > 0.5f)
            senkiseki3::dlss::ngx.reset = true;
          // Periodic diagnostic: confirms jitter is non-zero, NGX accumulation
          // (reset) is stable, captured color is stable (fmt/dims churn would
          // recreate the feature every frame -> no accumulation), and the game's
          // ViewProjection is stable when the camera is static (a large vpd while
          // "standing still" means the game bakes per-frame camera movement/jitter
          // into its matrices, so MVs are legitimately non-zero).
          static int jitter_log_count = 0;
          if (shader_injection.dlaa_debug_logging > 0.5f && (++jitter_log_count % 60 == 0)) {
            char buf[256];
            int cw = 0, ch = 0, cfmt = 0;
            if (d->captured_color_res.handle) {
              auto cdesc = dev->get_resource_desc(d->captured_color_res);
              cw = (int)cdesc.texture.width; ch = (int)cdesc.texture.height;
              cfmt = (int)cdesc.texture.format;
            }
            float vp_delta = 0.f;
            for (int i = 0; i < 16; ++i)
              vp_delta += std::fabs(d->curr_view_proj[i] - d->prev_view_proj[i]);
            int mw = 0, mh = 0, mfmt = 0;
            if (d->motion_texture.handle) {
              auto mdesc = dev->get_resource_desc(d->motion_texture);
              mw = (int)mdesc.texture.width; mh = (int)mdesc.texture.height;
              mfmt = (int)mdesc.texture.format;
            }
            int dw = 0, dh = 0, dfmt = 0;
            if (d->captured_depth_res.handle) {
              auto ddesc = dev->get_resource_desc(d->captured_depth_res);
              dw = (int)ddesc.texture.width; dh = (int)ddesc.texture.height;
              dfmt = (int)ddesc.texture.format;
            }
            snprintf(buf, sizeof(buf),
              "[DLAA] f=%u px=(%.3f,%.3f) jpx=(%.3f,%.3f) s=%.0f reset=%d feature=%s color=%ux%u fmt=%d vpd=%.4f po=%d motion=%ux%u fmt=%d depth=%ux%u fmt=%d src=0x%08X dcf=%u vpf=%u pvf=%u dh=0x%llX cbv=0x%llX",
              d->frame_index,
              d->jitter_x * d->viewport_w * 0.5f, -d->jitter_y * d->viewport_h * 0.5f,
              jitter_px_x, jitter_px_y, 1.f,
              senkiseki3::dlss::ngx.reset ? 1 : 0,
              senkiseki3::dlss::ngx.feature ? "yes" : "no",
              cw, ch, cfmt, vp_delta,
              (int)shader_injection.dlaa_per_object_motion, mw, mh, mfmt,
              dw, dh, dfmt, d->depth_source_hash,
              d->depth_capture_frame, d->vp_read_frame, d->prev_vp_frame,
              (unsigned long long)d->depth_capture_res_handle,
              (unsigned long long)d->vp_cbv_handle);
            MotionReportLog(reshade::log::level::info, buf);
          }
          // Motion vectors are already in pixel space.
          float mv_scale_x = 1.f, mv_scale_y = 1.f;
          // ── Phase 3 fix: use the LIVE game t0 (composite) as the DLSS color
          // source. The event capture can fail/poison under the HDR mod (hash-0
          // "Pipeline not found" skip, or our own NGX-output t0 bind re-firing
          // the capture hook), so prefer what the game ACTUALLY bound here.
          ID3D11Resource* color_src_res = d->live_color_res
              ? d->live_color_res
              : reinterpret_cast<ID3D11Resource*>(d->captured_color_res.handle);
          src = color_src_res;
          // Tunic rule: history is only continuous if the previous PRESENT
          // evaluated. RunDLAA can skip presents (no deploy that frame), so
          // reset on a real gap. A second eval in the SAME present (last eval
          // present == this present) keeps history.
          if (d->last_eval_present == UINT64_MAX ||
              (d->last_eval_present != d->present_index &&
               d->last_eval_present + 1u != d->present_index)) {
            senkiseki3::dlss::ngx.reset = true;
            d->dof_depth_history_valid = false;
          }
          dlaa_ok = senkiseki3::dlss::EvaluateDLSS(cl, src, ngx_out, mv, dep,
                       jitter_px_x, jitter_px_y, mv_scale_x, mv_scale_y);
          // The DLSS output texture may have been recreated by the eval (e.g.
          // the float-output toggle changed its format) — refresh the pointer.
          ngx_out = reinterpret_cast<ID3D11Resource*>(senkiseki3::dlss::ngx.output_texture.Get());
          if (dlaa_ok) {
            ++d->evals_this_frame;  // diag: count evals/present (must be 1)
            d->last_eval_present = d->present_index;
            // Restore the scene alpha into the DLSS output: the bloom chain
            // reads the scene alpha as its glow mask, and DLSS does not resolve
            // alpha, so the resolved RGB is recomposited before the consumers
            // below see the NGX output.
            if (HdrFinalPathActive(cmd_list)) {
              auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
              if (nd && src && senkiseki3::dlss::ngx.output_texture) {
                D3D11_TEXTURE2D_DESC out_desc = {};
                senkiseki3::dlss::ngx.output_texture->GetDesc(&out_desc);
                if (out_desc.Format != DXGI_FORMAT_UNKNOWN) {
                  if (!d->alpha_restore_tex || !d->alpha_restore_uav ||
                      d->alpha_restore_w != out_desc.Width || d->alpha_restore_h != out_desc.Height ||
                      d->alpha_restore_format != out_desc.Format) {
                    if (d->alpha_restore_uav) { d->alpha_restore_uav->Release(); d->alpha_restore_uav = nullptr; }
                    if (d->alpha_restore_tex) { d->alpha_restore_tex->Release(); d->alpha_restore_tex = nullptr; }
                    d->alpha_restore_w = 0u;
                    d->alpha_restore_h = 0u;
                    d->alpha_restore_format = DXGI_FORMAT_UNKNOWN;
                    D3D11_TEXTURE2D_DESC td = {};
                    td.Width = out_desc.Width;
                    td.Height = out_desc.Height;
                    td.MipLevels = 1;
                    td.ArraySize = 1;
                    td.Format = out_desc.Format;
                    td.SampleDesc.Count = 1;
                    td.Usage = D3D11_USAGE_DEFAULT;
                    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                    D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
                    uavd.Format = out_desc.Format;
                    uavd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
                    if (SUCCEEDED(nd->CreateTexture2D(&td, nullptr, &d->alpha_restore_tex))) {
                      if (SUCCEEDED(nd->CreateUnorderedAccessView(
                              d->alpha_restore_tex, &uavd, &d->alpha_restore_uav))) {
                        d->alpha_restore_w = out_desc.Width;
                        d->alpha_restore_h = out_desc.Height;
                        d->alpha_restore_format = out_desc.Format;
                      }
                    }
                    if (!d->alpha_restore_uav) {
                      if (d->alpha_restore_tex) { d->alpha_restore_tex->Release(); d->alpha_restore_tex = nullptr; }
                      LogThrottled("alpha-restore-create", reshade::log::level::warning, 1u, 120u,
                                   "[DLAA] alpha restore target create failed; DLSS output keeps the NGX alpha");
                    }
                  }
                  if (d->alpha_restore_tex && d->alpha_restore_uav) {
                    if (!d->alpha_restore_cs) {
                      nd->CreateComputeShader(__dlss_alpha_restore.data(),
                                              static_cast<SIZE_T>(__dlss_alpha_restore.size()), nullptr,
                                              &d->alpha_restore_cs);
                    }
                    if (!d->alpha_restore_cb) {
                      D3D11_BUFFER_DESC bd = {};
                      bd.ByteWidth = 16;
                      bd.Usage = D3D11_USAGE_DYNAMIC;
                      bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                      bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                      nd->CreateBuffer(&bd, nullptr, &d->alpha_restore_cb);
                    }
                    if (d->alpha_restore_cs && d->alpha_restore_cb) {
                      D3D11_SHADER_RESOURCE_VIEW_DESC dlss_srvd = {};
                      dlss_srvd.Format = out_desc.Format;
                      dlss_srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                      dlss_srvd.Texture2D.MipLevels = 1;
                      ID3D11ShaderResourceView* dlss_srv = nullptr;
                      nd->CreateShaderResourceView(ngx_out, &dlss_srvd, &dlss_srv);
                      D3D11_TEXTURE2D_DESC scene_desc = {};
                      reinterpret_cast<ID3D11Texture2D*>(src)->GetDesc(&scene_desc);
                      D3D11_SHADER_RESOURCE_VIEW_DESC scene_srvd = {};
                      scene_srvd.Format = scene_desc.Format;
                      scene_srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                      scene_srvd.Texture2D.MipLevels = 1;
                      ID3D11ShaderResourceView* scene_srv = nullptr;
                      nd->CreateShaderResourceView(src, &scene_srvd, &scene_srv);
                      if (dlss_srv && scene_srv) {
                        D3D11_MAPPED_SUBRESOURCE map = {};
                        if (SUCCEEDED(cl->Map(d->alpha_restore_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
                          float* p = static_cast<float*>(map.pData);
                          p[0] = (float)out_desc.Width;
                          p[1] = (float)out_desc.Height;
                          p[2] = 0.f;
                          p[3] = 0.f;
                          cl->Unmap(d->alpha_restore_cb, 0);
                        }
                        ID3D11ShaderResourceView* alpha_srvs[2] = {dlss_srv, scene_srv};
                        cl->CSSetShaderResources(0, 2, alpha_srvs);
                        cl->CSSetConstantBuffers(0, 1, &d->alpha_restore_cb);
                        cl->CSSetUnorderedAccessViews(0, 1, &d->alpha_restore_uav, nullptr);
                        cl->CSSetShader(d->alpha_restore_cs, nullptr, 0);
                        cl->Dispatch((out_desc.Width + 7) / 8, (out_desc.Height + 7) / 8, 1);
                        ID3D11UnorderedAccessView* null_alpha_uav = nullptr;
                        cl->CSSetUnorderedAccessViews(0, 1, &null_alpha_uav, nullptr);
                        ID3D11ShaderResourceView* null_alpha_srvs[2] = {};
                        cl->CSSetShaderResources(0, 2, null_alpha_srvs);
                        ID3D11Buffer* null_alpha_cb = nullptr;
                        cl->CSSetConstantBuffers(0, 1, &null_alpha_cb);
                        cl->CSSetShader(nullptr, nullptr, 0);
                        // Every consumer of the NGX output (the t0 bind below,
                        // the DOF producer slot, the final) must see the alpha.
                        cl->CopyResource(ngx_out, d->alpha_restore_tex);
                      } else {
                        LogThrottled("alpha-restore-srv", reshade::log::level::warning, 1u, 120u,
                                     "[DLAA] alpha restore SRV create failed; DLSS output keeps the NGX alpha");
                      }
                      if (dlss_srv) { dlss_srv->Release(); }
                      if (scene_srv) { scene_srv->Release(); }
                    }
                  }
                }
              }
            }
            std::array<renodx::utils::dlss::debug::TaggedResource, 7> tagged_resources = {
                renodx::utils::dlss::debug::TaggedResource{
                    .tag = renodx::utils::dlss::debug::Tag::SCALING_INPUT_COLOR,
                    .resource = {reinterpret_cast<uintptr_t>(src)},
                    .frame_index = d->frame_index,
                    .name = "dlss-input-color",
                },
                renodx::utils::dlss::debug::TaggedResource{
                    .tag = renodx::utils::dlss::debug::Tag::DEPTH,
                    .resource = {reinterpret_cast<uintptr_t>(dep)},
                    .frame_index = d->frame_index,
                    .name = "dlss-depth",
                },
                renodx::utils::dlss::debug::TaggedResource{
                    .tag = renodx::utils::dlss::debug::Tag::MOTION_VECTORS,
                    .resource = d->velocity_texture,
                    .frame_index = d->frame_index,
                    .name = "dlss-motion-vectors",
                },
                renodx::utils::dlss::debug::TaggedResource{
                    .tag = renodx::utils::dlss::debug::Tag::SCALING_OUTPUT_COLOR,
                    .resource = {reinterpret_cast<uintptr_t>(ngx_out)},
                    .frame_index = d->frame_index,
                    .name = "dlss-output",
                },
                renodx::utils::dlss::debug::TaggedResource{
                    .tag = renodx::utils::dlss::debug::Tag::OTHER,
                    .resource = d->motion_texture,
                    .frame_index = d->frame_index,
                    .name = "per-object-motion",
                },
                renodx::utils::dlss::debug::TaggedResource{
                    .tag = renodx::utils::dlss::debug::Tag::OTHER,
                    .resource = d->effect_mask_texture,
                    .frame_index = d->frame_index,
                    .name = "effect-mask",
                },
                renodx::utils::dlss::debug::TaggedResource{
                    .tag = renodx::utils::dlss::debug::Tag::OTHER,
                    .resource = {(d->dof_depth_ready_this_frame
                                      ? reinterpret_cast<uintptr_t>(d->dof_depth_tex[d->dof_depth_write_index])
                                      : 0u)},
                    .frame_index = d->frame_index,
                    .name = "dof-stable-depth",
                },
            };
            size_t tagged_count = 0u;
            for (const auto resource : tagged_resources) {
              if (resource.resource.handle == 0) continue;
              tagged_resources[tagged_count++] = resource;
            }
            if (d->tagged_provider &&
                !renodx::utils::dlss::debug::PublishTaggedResources(
                    *d->tagged_provider, std::span(tagged_resources).first(tagged_count))) {
              reshade::log::message(reshade::log::level::error,
                                    "Senkiseki DLAA: could not publish diagnostic resources.");
            }
            // DIAGNOSTIC: NGX output luma (pure 0 vs dark content) ~1 Hz.
            static int luma_log_count = 0;
            if (shader_injection.dlaa_debug_logging > 0.5f && (++luma_log_count % 60 == 0) &&
                EnsureNgxDumpStaging(dev, d, w, h)) {
              LogNgxOutputLuma(cl, d);
            }
          } else {
            // The eval can free the NGX output before failing; clear stale publications.
            if (d->tagged_provider) {
              (void)renodx::utils::dlss::debug::PublishTaggedResources(*d->tagged_provider, {});
            }
            d->dlaa_diag.eval_fail++;
            if (senkiseki3::dlss::ngx.eval_failed)
              DlaaDiagSet(d, kDlaaReasonNgxEvalFailed,
                          "NGX evaluate failed (retrying with reset)");
            else if (senkiseki3::dlss::ngx.create_failed)
              DlaaDiagSet(d, kDlaaReasonNgxFeatureFailed, "DLSS feature create failed (latched)");
            else if (senkiseki3::dlss::ngx.output_texture == nullptr)
              DlaaDiagSet(d, kDlaaReasonNgxOutputFailed, "NGX output texture create failed");
            else
              DlaaDiagSet(d, kDlaaReasonEvalFalse, "EvaluateDLSS returned false");
          }
        }
      } else {
        DlaaDiagSet(d, kDlaaReasonEvalFalse,
                    "eval prerequisites missing (cl=%d src=%d mv=%d dep=%d ngxOut=%d)",
                    cl ? 1 : 0, src ? 1 : 0, mv ? 1 : 0, dep ? 1 : 0, ngx_out ? 1 : 0);
      }
      // Replace the game's color SRV with the DLAA output (falcomengine-plus
      // pattern). In MV debug mode the velocity SRV is already bound above.
      if (dlaa_ok && shader_injection.dlaa_debug_view <= 0.5f) {
        static int fmt_log = 0;
        if (shader_injection.dlaa_debug_logging > 0.5f && ++fmt_log <= 2) {
          D3D11_TEXTURE2D_DESC ngx_desc = {};
          senkiseki3::dlss::ngx.output_texture->GetDesc(&ngx_desc);
          char buf[96];
          snprintf(buf, sizeof(buf), "[DLAA] NGX output: %ux%u fmt=%d",
                   ngx_desc.Width, ngx_desc.Height, (int)ngx_desc.Format);
          MotionReportLog(reshade::log::level::info, buf);
        }
        if (!BindDlaaOutputSrv(cl, color_slot))
          LogThrottled("ngx-srv-fail", reshade::log::level::warning, 1u, 120u,
                       "[DLAA] Failed to create SRV for NGX output");
      }
    }
  }

  // Keep a previous-frame color copy for the reprojection debug mode.
  if (shader_injection.dlaa_debug_view >= 1.f && (d->live_color_res || d->captured_color_res.handle)) {
    auto* cl2 = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
    if (cl2 && d->prev_color_texture.handle) {
      auto* prev_native = reinterpret_cast<ID3D11Resource*>(d->prev_color_texture.handle);
      auto* cur_native = d->live_color_res
          ? d->live_color_res
          : reinterpret_cast<ID3D11Resource*>(d->captured_color_res.handle);
      cl2->CopyResource(prev_native, cur_native);
    }
  }

  // A+C: promote this frame's depth to prev_depth for the NEXT frame's
  // depth-reprojection consistency check. CopyResource needs identical
  // formats, so only copy when the source is R24G8_TYPELESS (our target).
  if (g_phase_depth_consistency >= 0.5f && d->captured_depth_res.handle) {
    auto rd = dev->get_resource_desc(d->captured_depth_res);
    if (rd.type == reshade::api::resource_type::texture_2d && (int)rd.texture.format == 44) {
      auto* cl3 = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
      if (cl3 && d->prev_depth_tex) {
        auto* dst = reinterpret_cast<ID3D11Resource*>(d->prev_depth_tex);
        auto* src = reinterpret_cast<ID3D11Resource*>(d->captured_depth_res.handle);
        cl3->CopyResource(dst, src);
        d->prev_depth_valid = true;
      }
    }
  }

  if (dlaa_ok) {
    d->dlaa_diag.eval_ok++;
    DlaaDiagOk(d);
  }
  d->frame_index++;
  return dlaa_ok;  // true = DLSS/debug output was bound at t0 on this draw
}

// ── Settings ──
renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "DLAAFGPage",
        .binding = &g_fg_page,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Page",
        .section = "",
        .tooltip = "Switch the settings page. DLAA: all existing DLAA settings. Frame Generation: FG controls and live status.",
        .labels = {"DLAA", "Frame Generation"},
    },
    new renodx::utils::settings::Setting{
        .key = "FGEnabled",
        .binding = &g_fg_enabled,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Frame Generation",
        .section = "Frame Generation",
        .tooltip = "DLSS Frame Generation master switch (Stage 0: proxy bring-up only, no generated frames yet). Requires DLAA enabled and Composite inject mode because FG consumes the post-DLAA HUD-less composite. Unavailable otherwise.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f && (int)shader_injection.dlaa_hdr_inject != 1; },
        .is_visible = [] { return g_fg_page > 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FGProxySpike",
        .binding = &g_fg_proxy_spike,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Proxy spike (dev)",
        .section = "Frame Generation",
        .tooltip = "Stage 0 diagnostic: exercise the DX12 proxy device and DX11->DX12 shared-frame sync without Streamline. Game presentation is unchanged. Default off.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page > 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FGLogStatus",
        .binding = &g_fg_log_status,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Status logging",
        .section = "Frame Generation",
        .tooltip = "Log FG proxy/Streamline state transitions and the 1 Hz spike summary. Default off.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page > 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FGStatus",
        .binding = nullptr,
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .default_value = 0.f,
        .label = "Status",
        .section = "Frame Generation",
        .tooltip = "Live FG pipeline status.",
        .on_draw = [] { return FgStatusDraw(); },
        .is_visible = [] { return g_fg_page > 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAEnabled",
        .binding = &shader_injection.dlaa_enabled,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 2.f,
        .label = "Anti-Aliasing",
        .section = "Antialiasing",
        .tooltip = "Off: no anti-aliasing (FXAA pass skipped, native copy). FXAA: the game's original FXAA (no replacement). DLAA: NVIDIA DLAA (requires nvngx_dlss.dll).",
        .labels = {"Off", "FXAA", "DLAA"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPreset",
        .binding = &shader_injection.dlaa_preset,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 3.f,
        .label = "DLSS Preset",
        .section = "Antialiasing",
        .labels = {"Default", "F-CNN", "J-T1", "K-T1", "L-T2", "M-T2"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAJitter",
        .binding = &shader_injection.dlaa_jitter_enabled,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Camera Jitter",
        .section = "Antialiasing",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAZeroMV",
        .binding = &shader_injection.dlaa_zero_mv,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Zero Motion Vectors",
        .section = "Antialiasing",
        .tooltip = "Forces all motion vectors to 0. A/B: if image looks similar, MVs aren't helping; if worse, MVs contribute useful info.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAMVThreshold",
        .binding = &shader_injection.dlaa_mv_threshold,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 0.f,
        .label = "MV Threshold (px)",
        .section = "Antialiasing",
        .tooltip = "Zeros CAMERA motion vectors below this magnitude. Kills static sub-pixel MV noise that poisons history. Per-object / Prev-Bone MVs have their own threshold: DLAAPerObjectMVThreshold.",
        .min = 0.f,
        .max = 5.f,
        .format = "%.2f",
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPerObjectMVThreshold",
        .binding = &g_phase_mv_threshold_object,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 0.f,
        .label = "Per-Object Motion Deadband (px)",
        .section = "Antialiasing",
        .tooltip = "Minimum per-object displacement accepted by the direct motion path. This replaces the former hidden 0.20px cutoff and also zeros the final per-object MV below the same value. Lower values retain subtle animation but can preserve subpixel noise; 0.00 disables the deadband. The camera path has its own DLAAMVThreshold.",
        .min = 0.f,
        .max = 5.f,
        .format = "%.2f",
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAVelocityFormat",
        .binding = &shader_injection.dlaa_velocity_format,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "32-bit Motion Vectors",
        .section = "Antialiasing",
        .tooltip = "MV texture precision A/B: r16g16_float (16-bit, default) vs r32g32_float (32-bit). 32-bit costs a little bandwidth; 16-bit is already exact for pixel-space MVs up to 2048px.",
        .labels = {"16-bit (r16g16)", "32-bit (r32g32)"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAExcludeEffects",
        .binding = &shader_injection.dlaa_exclude_effects,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Exclude Effects from DLAA",
        .section = "Antialiasing",
        .tooltip = "Masks particles/effects out of DLAA: they get an off-screen motion vector so DLSS falls back to the current frame (no temporal shimmer/ghosting).",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAADepthSource",
        .binding = &shader_injection.dlaa_depth_source,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Depth Source",
        .section = "Antialiasing",
        .tooltip = "Which pass's depth DLAA uses. Auto = last full-res depth push (may be wrong). Pick the one that shows a real depth map in MV Debug=Depth. See scan log.",
        .labels = {"Auto", "0x0E83E74E", "0x55D61207", "0x322E20D4"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAForceReset",
        .binding = &shader_injection.dlaa_force_reset,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Force Reset (No History)",
        .section = "Antialiasing",
        .tooltip = "Forces NGX InReset=1 every frame (no temporal accumulation). A/B test: if identical to Off, history is already disabled.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPerObjectMotion",
        .binding = &shader_injection.dlaa_per_object_motion,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Per-Object Motion",
        .section = "Antialiasing",
        .tooltip = "Camera Only: camera reprojection MVs only. Per-Object: patched character VSs re-skin with the PREVIOUS frame's per-character bone matrices and provide the object delta to the selected motion transport. Prev-Bone: same mechanism reserved for the deeper prev-bone debug view. Requires Phase B bind mode (NoBind/Minimal off) and a restart.",
        .labels = {"Camera Only", "Per-Object", "Prev-Bone"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAVelocityScale",
        .binding = &shader_injection.dlaa_velocity_scale,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 1.f,
        .label = "Velocity Scale",
        .section = "Antialiasing",
        .min = 0.1f,
        .max = 5.f,
        .format = "%.2f",
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAADebugView",
        .binding = &shader_injection.dlaa_debug_view,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "MV Debug",
        .section = "Antialiasing",
        .labels = {"Off", "HSV", "Arrows", "Magnitude", "Reproj", "Depth"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAADebugScale",
        .binding = &shader_injection.dlaa_debug_scale,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 50.f,
        .label = "MV Debug Scale",
        .section = "Antialiasing",
        .min = 1.f,
        .max = 200.f,
        .format = "%.0f",
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f && shader_injection.dlaa_debug_view >= 1.f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAFlagIsHDR",
        .binding = &shader_injection.dlaa_flag_is_hdr,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Flag: HDR Input",
        .section = "Antialiasing",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAFlagDepthInverted",
        .binding = &shader_injection.dlaa_flag_depth_inverted,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Flag: Depth Inverted",
        .section = "Antialiasing",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAFlagAutoExposure",
        .binding = &shader_injection.dlaa_flag_auto_exposure,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Flag: Auto Exposure",
        .section = "Antialiasing",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAHdrInject",
        .binding = &shader_injection.dlaa_hdr_inject,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 2.f,
        .label = "HDR Pre-ToneMap Inject",
        .section = "Antialiasing",
        .tooltip = "Where DLAA runs the DLSS pass. Auto: runs at the final_blending draw (raw untonemapped scene) when the HDR mod (renodx-senkiseki.addon64) is loaded, so the HDR mod tone maps the DLAA'd image itself. Pre-ToneMap: force that path. Composite: run DLSS on the finished composite at FXAA (post-DOF/post-tonemap); with the HDR mod the FXAA draw runs on the DLAA output so the HDR swapchain stays fed.",
        .labels = {"Auto", "Pre-ToneMap", "Composite"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAADofStableDepth",
        .binding = &g_dof_stable_depth,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "DOF Depth Stabilization",
        .section = "Antialiasing",
        .tooltip = "Pre-ToneMap only. Feeds the game's depth-of-field blend a temporally stabilized depth so the sharp/blurred edge does not flicker with the DLAA jitter.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAHdrFloatOut",
        .binding = &shader_injection.dlaa_hdr_float_out,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "HDR: Float DLSS Output",
        .section = "Antialiasing",
        .tooltip = "Makes the DLSS output texture r16g16b16a16_float instead of r8g8b8a8. The 8-bit UNORM output clamps highlight values before the HDR mod's tone map / swapchain proxy can recover them (clipping/banding). Float preserves the range and applies on BOTH Pre-ToneMap and Composite when the HDR mod is loaded; without the HDR mod, Composite stays 8-bit. Recreates the DLSS feature once on toggle.",
        .labels = {"Off (8-bit)", "On (r16 float)"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAADebugLogging",
        .binding = &shader_injection.dlaa_debug_logging,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Debug Logging",
        .section = "Antialiasing",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhase0Logging",
        .binding = &shader_injection.dlaa_phase0_logging,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Phase 0 Probe Logging",
        .section = "Antialiasing",
        .tooltip = "Prev-pose feasibility probe (bone-buffer SRV pushes at vertex t0, per-object VS skinned/world detection, buffer handle reuse, and vertex-buffer BindFlags to detect GPU-skinned UAV buffers for the Luma-style prev-vertex capture). Kept SEPARATE from Debug Logging so bone logs aren't buried in general spam.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseBDebugLogging",
        .binding = &shader_injection.dlaa_phaseb_debug_logging,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Phase B / Motion Debug Logging",
        .section = "Antialiasing",
        .tooltip = "Isolates the Phase B generic VS patch + per-object motion logs (patched-VS bind, prevVP/prev-bone/prev-World slots, motion RTV append/skip, and the patched-draw output-merger state) from the general Debug Logging spam. Turn this ON with Debug Logging OFF to see ONLY the Phase B / motion machinery.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseBVelDebug",
        .binding = &g_phaseb_vel_debug,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Phase B Velocity Encode Debug",
        .section = "Antialiasing",
        .tooltip = "Diagnostic: make the patched VS encode a RAW NDC component instead of the prevNDC-curNDC delta, so the motionBuf readback reveals whether the injected cur/prev skin NDC is sane (character at screen center -> zeroVel) or NaN (all-zeros -> the injected skin is broken). 0=normal delta, 1=curNDC.x, 2=prevNDC.x, 3=curNDC.y, 4=prevNDC.y, 5=RAW DELTA with a wide +-4 NDC range (zeroVel => delta~0, pos/neg => real finite delta, noData => delta NaN), 6=BOTH skins in one code (Ix=curNDC.x, Iy=prevNDC.x) so a single motionBuf center readback shows which skin is displaced, 7=FULL-RESOLUTION (1px) scan of the motion buffer: counts EVERY non-zeroVel pixel and lists the largest decoded deltas with locations (the 4px readback hides scattered large-delta pixels -> random HSV spots at still). Restart-gated (read at shader patch time).",
        .labels = {"Off", "Cur NDC X", "Prev NDC X", "Cur NDC Y", "Prev NDC Y", "Raw Delta (wide)", "CurX + PrevX", "Full-Resolution Scan"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseBVelFullMV",
        .binding = &g_phaseb_vel_full_mv,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase B Full Motion Vector (A/B)",
        .section = "Antialiasing",
        .tooltip = "Full-MV A/B: On (DEFAULT) = the patched VS encodes the COMPLETE screen-space motion (prevBone x previous VP - curBone x current VP) directly — the exact MV DLAA expects, no decomposition. Off = object-only delta (curVP for both skins; the compute adds the object delta onto the depth-reprojected camera path), which has a camera x object cross-term error that makes the per-object MVs wrong and the character shake/jitter when both the camera and the character move (chase cam + walking). Requires a restart (read at shader patch time).",
        .labels = {"Object-only", "Full-MV"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseBVelFrameDump",
        .binding = &g_phaseb_vel_frame_dump,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 0.f,
        .label = "Phase B Velocity Frame Burst (diagnostic)",
        .section = "Antialiasing",
        .tooltip = "Diagnostic: set to N (e.g. 90) to decode the per-object delta (px) at the alpha-box center EVERY frame for N frames and log it. The 1/sec motionBuf readback classifies the delta into bands and its zeroVel band hides deltas up to several px, so an oscillating per-object delta reads as 'clean' while the HSV debug view shows the character covered in changing colors. The burst reveals the exact temporal pattern: smooth small sine at still = real idle motion; alternating 0/large or random garbage = stale/wrong prev snapshot. Stand still ~2s then walk ~2s, then paste the [DLAA] burst lines. Auto-resets to 0 when done.",
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseBBurstFrames",
        .binding = &g_phaseb_burst_frames,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 90.f,
        .label = "Phase B Auto-Burst Length (frames)",
        .section = "Antialiasing",
        .tooltip = "Diagnostic: length in frames of the automatic velocity burst that DLAAPhaseBCharMotionDebug arms once when switched on (also re-arms on each Off->On edge). Default 90; raise up to 600 so the burst spans a reported flicker window. Only used when DLAAPhaseBVelFrameDump is 0.",
        .min = 1.f,
        .max = 600.f,
        .format = "%.0f",
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    // ROOT-CAUSE fixes (A/B, live — test each separately):
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseStaticCameraSC",
        .binding = &g_phase_static_camera_shortcircuit,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Phase B Static Camera Short-Circuit (A/B)",
        .section = "Antialiasing",
        .tooltip = "Root-cause fix 1: when the ViewProjection is unchanged (max |prevVP-curVP| < 1e-4), SKIP the depth reprojection (prevPx = current pixel). At a still camera the reprojection is a mathematical identity that only injects float round-trip noise (~0.01-0.02px on the near character) — the yellow/purple HSV spots. With this ON, static velocity is exactly 0 at the source (no threshold involved). Test SEPARATELY from DLAAPhaseObjectDeltaDirect.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseObjectDeltaDirect",
        .binding = &g_phase_object_delta_direct,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase B Object Delta Direct",
        .section = "Antialiasing",
        .tooltip = "Character pixels use the exact jitter-corrected per-object delta directly (sub-0.2px values are snapped to zero), rather than the old 12..20px confidence blend that discarded normal low-speed character motion. Full-MV: the delta is the complete screen-space motion. Object-only: it is added to the camera path.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseBStrictPrev",
        .binding = &g_phaseb_strict_prev,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase B Strict Prev-Bone (A/B)",
        .section = "Antialiasing",
        .tooltip = "Root-cause fix 3: only use a prev-bone snapshot when it is EXACTLY 1 frame old. Default (Off) allows a 2-frame-old prev, whose 2-frame accumulated delta intermittently crosses the 12px confidence gate -> the flashing yellow/purple HSV regions on intermittently-drawn parts (and wrong-magnitude MVs that poison DLSS when they move). On = anything stale is forced to prev=cur (delta 0, camera path): every-frame parts keep their constant real MV, intermittent parts go stable. Live (no restart).",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseObjectDepthTest",
        .binding = &g_phase_object_depth_test,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase Object Depth Test",
        .section = "Antialiasing",
        .tooltip = "Reject stale per-object MVs where the character is occluded. The patched Phase E PS stores the character's clip z/w in the motion target; the velocity compute only uses the object MV when that matches the captured scene depth (within DLAAPhaseObjectDepthEps). A mismatch means a later-drawn surface (e.g. a wall) covers the character, so the compute falls back to the correct camera MV of the visible surface. Fixes occluded characters smearing their motion onto foreground geometry. Live.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseObjectDepthEps",
        .binding = &g_phase_object_depth_eps,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 0.001f,
        .label = "Phase Object Depth Epsilon",
        .section = "Antialiasing",
        .tooltip = "Clip-z tolerance for the object-depth visibility test. The scene depth is R24G8 (24-bit unorm, ~6e-8 quantization in clip-z), so 0.001 comfortably absorbs quantization while still rejecting any meaningful occlusion gap. Smaller = stricter; larger = more forgiving. Live.",
        .min = 0.00001f,
        .max = 0.1f,
        .format = "%.5f",
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    // Character motion diagnostics and copyable report.
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseBCharMotionDebug",
        .binding = &g_char_motion_debug,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Character Motion Debug Logs",
        .section = "Antialiasing",
        .tooltip = "Capture character motion diagnostics, including snapshot ownership, motion output decisions, rigid weapons, root-bone samples, and one automatic velocity burst. Root readbacks are sampled once per snapshot per 60 frames outside a diagnostic burst. Toggle Off then On to start a new report and re-arm the burst.",
        .labels = {"Off", "On"},
        .on_change_value = [](float, float current) {
          if (current > 0.5f) {
            std::unique_lock lock(g_character_motion_report.mutex);
            g_character_motion_report.lines.clear();
            g_character_motion_report.bytes = 0;
            g_character_motion_report.dropped = 0;
            ++g_character_report_generation;
          } },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAWeaponMotionDebug",
        .binding = &g_weapon_motion_debug,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Weapon Logs",
        .section = "Antialiasing",
        .tooltip = "Capture weapon motion diagnostics for Copy Report. Device loss detected during diagnostic readback or pixel-shader creation saves recent draws to renodx-dev/dump/phaseb/drawtrace.log. Start with Weapon Logs enabled to capture the suspect shader bytecode. Toggle off and on to start a fresh report.",
        .labels = {"Off", "On"},
        .on_change_value = [](float, float current) {
          if (current > 0.5f) {
            std::unique_lock lock(g_weapon_motion_report.mutex);
            g_weapon_motion_report.lines.clear();
            g_weapon_motion_report.bytes = 0;
            g_weapon_motion_report.dropped = 0;
            ++g_character_report_generation;
          } },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAACopyCharacterMotionReport",
        .binding = nullptr,
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .default_value = 0.f,
        .label = "Motion Report",
        .section = "Antialiasing",
        .tooltip = "Copy the recent character motion diagnostics. Turn on Character Motion Debug Logs, reproduce the problem, then copy the report.",
        .on_draw = [] {
          if (ImGui::Button("Copy Report")) {
            std::string report;
            char header[512];
            snprintf(header, sizeof(header),
                     "Senkiseki DLAA motion report v2\nAA=%.0f per_object=%.0f phaseB=%.0f phaseE=%.0f rigid_weapons=%.0f strict_prev=%.0f character_logs=%.0f weapon_logs=%.0f\n",
                     shader_injection.dlaa_enabled, shader_injection.dlaa_per_object_motion,
                     g_phaseb_enabled, g_phasee_enabled, g_phase_rigid_weapons,
                     g_phaseb_strict_prev, g_char_motion_debug, g_weapon_motion_debug);
            report = header;
            if (g_weapon_motion_debug > 0.5f) {
              char weapon_settings[256];
              snprintf(weapon_settings, sizeof(weapon_settings),
                       "Weapon motion settings: objectDepthTest=%.0f objectDepthEpsilon=%.6f objectDeadbandPx=%.4f cameraDeadbandPx=%.4f directObjectDelta=%.0f fullMotion=%.0f\n",
                       g_phase_object_depth_test, g_phase_object_depth_eps, g_phase_mv_threshold_object,
                       shader_injection.dlaa_mv_threshold, g_phase_object_delta_direct, g_phaseb_vel_full_mv);
              report += weapon_settings;
              report += "Moving-candidate scan: samples G-buffer draws over 128 frames, with at most eight samples per frame. World c44 and VP c10 are hypotheses; shared buffers, sampling gaps and the budget can hide or misidentify movement. Root and pose samples use up to 256 structured-buffer elements from the bound SRV; byte changes do not prove visible movement. No entry does not prove a draw was stationary.\n";
              report += "Motion tiles: 8x8 screen regions, sampled every fourth pixel in each axis; cells are carrier writes / range rejections / raw carrier vectors at least the object deadband. These raw counts precede jitter correction and depth rejection; pixel-to-draw identity is not measured.\n";
            }
            report += "Snapshot missing reasons: 1=capture gated, 2=missing b0 or VB, 3=missing bone SRV, 4=missing or non-buffer resource, 5=not structured stride-64, 6=snapshot allocation failed, 7=ownership rejected.\n";
            report += "Ownership reasons describe the original key: 0=selected, 1=no previous-frame slot, 2=no matching owner/serial, 3=multiple previous slots or bone handles, 4=not evaluated. Alternate lines identify a different selected key. charmv roots and age describe the original key; sel may refer to the alternate. readbackMask bits 0..4 indicate successful reads of game and prev0..3.\n";
            {
              std::shared_lock lock(g_character_motion_report.mutex);
              if (g_char_motion_debug > 0.5f) {
                report += "Character lines dropped: " + std::to_string(g_character_motion_report.dropped) + "\n";
                for (const auto& line : g_character_motion_report.lines) {
                  report += line;
                  report += '\n';
                }
              }
            }
            {
              std::shared_lock lock(g_weapon_motion_report.mutex);
              if (g_weapon_motion_debug > 0.5f) {
                report += "Weapon lines dropped: " + std::to_string(g_weapon_motion_report.dropped) + "\n";
                for (const auto& line : g_weapon_motion_report.lines) {
                  report += line;
                  report += '\n';
                }
              }
            }
            ImGui::SetClipboardText(report.c_str());
          }
          return false; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    // Phase B generic-patch isolation (crash bisection).
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseB",
        .binding = &g_phaseb_enabled,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase B Generic VS Patch",
        .section = "Antialiasing",
        .tooltip = "Generic DXBC patcher: adds prev-bone re-skin + prevVP to every skinned VS at pipeline creation (per-object motion MVs without per-shader HLSL).",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseE",
        .binding = &g_phasee_enabled,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase E Dedicated Motion RTV",
        .section = "Antialiasing",
        .tooltip = "Generic dedicated motion target: Phase B writes the raw object delta into existing TEXCOORD10.xy. Phase E classifies PSs structurally, but keeps their original bytecode at creation; it lazily creates/binds a patched twin only for a live patched-VS + exact three-RT G-buffer draw, then restores the original PS before every other draw. Requires restart.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseWRigidWeapon",
        .binding = &g_phase_rigid_weapons,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase W: Weapons/Accessories",
        .section = "Antialiasing",
        .tooltip = "Patch weapon/accessory rigid objects (LightDirForChar) with per-object motion. Off = these objects are NOT patched and fall back to camera (depth-reprojected) MVs only. Requires restart (read at shader patch time).",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseWRigidItem",
        .binding = &g_phase_rigid_items,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase W: Held Items (books)",
        .section = "Antialiasing",
        .tooltip = "Patch rim-lit held-item rigid objects like books/torches (RimLitColor + WorldViewProjection) with per-object motion. Off = these objects are NOT patched and fall back to camera (depth-reprojected) MVs only. Requires restart (read at shader patch time).",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseWItemDump",
        .binding = &g_phase_item_dump,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Phase W: Item Dump Logs",
        .section = "Antialiasing",
        .tooltip = "Diagnostic: dump ORIGINAL + PATCHED VS bytecode for rigid ITEMS only (books/torches, RimLitColor + WorldViewProjection) to renodx-dev/dump/phasew/ and append each rigid-item draw to phasew/item.log. Use to isolate a hang caused by patching held items. Requires restart.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseDepthConsistency",
        .binding = &g_phase_depth_consistency,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Depth Reprojection Consistency",
        .section = "Antialiasing",
        .tooltip = "Previous-depth validation: compare the reprojected previous pixel's predicted depth against the previous frame's captured depth. A mismatch (disocclusion, or a moving surface like a held item) marks the pixel invalid so DLSS falls back to the current frame instead of smearing. Live.",
        .labels = {"Off", "On"},
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseDepthConsistencyEps",
        .binding = &g_phase_depth_consistency_eps,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 0.15f,
        .label = "Depth Consistency Epsilon",
        .section = "Antialiasing",
        .tooltip = "Tolerance (clip-z, 0..1) for the depth-consistency check. Depth is R24G8 (~6e-8 quantization); a few px of parallax is ~1e-3..1e-2. Smaller = stricter, larger = more forgiving. Live.",
        .min = 0.0001f,
        .max = 0.2f,
        .format = "%.4f",
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseDepthConsistencySoft",
        .binding = &g_phase_depth_consistency_soft,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 0.1f,
        .label = "Depth Consistency Soft Band",
        .section = "Antialiasing",
        .tooltip = "Soft falloff width (clip-z) past the epsilon, over which the confidence ramps down to invalid. Larger = smoother valid/invalid transition (less flicker at the boundary). Live.",
        .min = 0.0001f,
        .max = 0.2f,
        .format = "%.4f",
        .is_enabled = [] { return shader_injection.dlaa_enabled > 1.5f; },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    // ── Shake-isolation diagnostics ──
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseMVComp",
        .binding = &g_phase_mv_comp,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Phase: MV Jitter Comp",
        .section = "Antialiasing",
        .tooltip = "DIAGNOSTIC: per-object jitter subtraction in the velocity shader A/B (Test A/B with MVJittered off). Off: if the character STOPS shaking, the character was never jittered (we were over-subtracting); if it still shakes, the character IS jittered and compensation isn't the cause.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAPhaseBDump",
        .binding = &g_phaseb_dump,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Phase B Evidence Dump",
        .section = "Antialiasing",
        .tooltip = "Write every patched VS's original + patched bytecode (0x<hash>.cso / 0x<new>.patched.cso) and a per-draw crash trace (drawtrace.log) to renodx-dev/dump/phaseb/. The LAST drawtrace line before a GPU TDR identifies the crashing draw.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    // ── CPU optimizations (A/B, live — enable ONE at a time against baseline) ──
    new renodx::utils::settings::Setting{
        .key = "DLAAOptPromoteDrawnOnly",
        .binding = &g_opt_promote_drawn_only,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 1: Promote Only Drawn Snaps",
        .section = "Antialiasing",
        .tooltip = "CPU opt 1: at present, only CopyResource(cur->prev) for prev-bone snapshots whose instance was drawn this frame. An undrawn snap's cur is byte-identical to its last capture, so the copy is a no-op — this removes hundreds of D3D11 copy commands per present with no content change. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptBindCaptureOnly",
        .binding = &g_opt_bind_capture_only,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 2: Capture Bones Only on G-Buffer",
        .section = "Antialiasing",
        .tooltip = "CPU opt 2: only run the per-instance prev-bone capture in MaybeBindPatchedVs on draws whose PS actually consumes the velocity encode (velocity-compatible packer PS). Depth/outline/low-res patched draws bind the identity placeholder instead (the encode is dropped there), saving the key COM queries + a full-bone-buffer CopyResource on every patched draw. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptDepthCache",
        .binding = &g_opt_depth_cache,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 4: Cache Depth-Writer Check",
        .section = "Antialiasing",
        .tooltip = "CPU opt 4: cache the _Globals buffer size at upload time (skips get_resource_desc per draw for tracked buffers). Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptSharedState",
        .binding = &g_opt_shared_state,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 5: Shared Per-Draw State",
        .section = "Antialiasing",
        .tooltip = "CPU opt 5: query GetCurrentState ONCE per draw in the draw hook and share the VS/PS hashes across all per-draw helpers, instead of ~6 redundant state lookups per draw. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptDescCache",
        .binding = &g_opt_desc_cache,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 6: Cache Non-Depth Views",
        .section = "Antialiasing",
        .tooltip = "CPU opt 6: OnPushDescriptorsCapture caches view handles already classified as NOT depth-format, so repeated t0/t1 pushes of the same material/color texture skip get_resource_from_view + get_resource_desc. Persistent (resource formats don't change). Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptRecMap",
        .binding = &g_opt_rec_map,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 7: _Globals Rec Index Map",
        .section = "Antialiasing",
        .tooltip = "CPU opt 7: FindGlobalsRec uses a handle->index map instead of a linear scan over up to 128 _Globals buffer records on every upload/draw lookup. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptJitterWriteSkip",
        .binding = &g_opt_jitter_write_skip,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 8: Skip Redundant VP Writes",
        .section = "Antialiasing",
        .tooltip = "CPU opt 8: skip the draw-time 64-byte _Globals jitter write when this buffer has not been re-uploaded since our last write this frame (upload_seq tracking; Map/Unmap invalidates). Behavior-preserving: the same bytes are already in place. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptColorCache",
        .binding = &g_opt_color_cache,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 10: Cache t0 Color Views",
        .section = "Antialiasing",
        .tooltip = "CPU opt 10: cache view -> resource for the t0 color capture (views map to one immutable resource; entries are dropped on destroy_resource_view). Removes get_resource_from_view from every repeated t0 SRV push. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptRtCache",
        .binding = &g_opt_rt_cache,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 12: Cache RTV0 Resource",
        .section = "Antialiasing",
        .tooltip = "CPU opt 12: OnBindRenderTargets resolves RTV0's resource only when the view handle changes (cached, invalidated on destroy_resource_view). Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptPsTwinTrack",
        .binding = &g_opt_ps_twin_track,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Opt 13: PS Twin Bind Tracking (A/B)",
        .section = "Antialiasing",
        .tooltip = "CPU opt 13 (A/B, default OFF): track whether the game rebound its PS since our Phase E twin swap (bind_pipeline event) so Ensure/RestorePhaseEPixelShader skip PSGetShader in steady state. Falls back to the proven query path on any doubt. If per-object MVs break with this ON, turn it OFF. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAOptMotionRtvCache",
        .binding = &g_opt_motion_rtv_cache,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Opt 14: Cache Motion RTV Compat",
        .section = "Antialiasing",
        .tooltip = "CPU opt 14: MaybeAppendMotionRtvStrict caches the live three-RTV G-buffer compatibility verdict (RTV descriptors are immutable; invalidated when one of the cached views is destroyed) instead of re-querying descs/resources on every character draw. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAACpuProfile",
        .binding = &g_cpu_profile,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "CPU Profile (DLAA)",
        .section = "Antialiasing",
        .tooltip = "Diagnostic: while DLAA mode is active, record QueryPerformanceCounter time per hook site (draw and its sub-timers, restore, vp-write, bind-vs, bind-rigid, motion-rtv, push-desc, bind-rt, buf-update, run-dlaa, present) for the last 30 frames. Nothing is written to the log; use Copy Report below. Live.",
        .labels = {"Off", "On"},
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAACpuProfileReport",
        .binding = nullptr,
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .default_value = 0.f,
        .label = "CPU Profile Report",
        .section = "Antialiasing",
        .tooltip = "Copy the last 30 recorded CPU profile frames: per-timer average, worst frame, calls per frame and worst single call.",
        .on_draw = [] {
          auto& state = g_cpu_profile_state;
          if (ImGui::Button("Copy Report")) {
            const uint32_t frames = state.filled;
            const double freq = (double)CpuFrequency();
            const double frame_count = (frames > 0u) ? (double)frames : 1.0;
            double avg_ms[kCpuSiteCount] = {};
            double max_ms[kCpuSiteCount] = {};
            double calls_per_frame[kCpuSiteCount] = {};
            double max_call_us[kCpuSiteCount] = {};
            uint64_t frame_time_sum = 0u;
            uint64_t frame_time_max = 0u;
            uint32_t frame_time_count = 0u;
            for (uint32_t f = 0u; f < frames; ++f) {
              const CpuProfileFrame& frame = state.ring[f];
              for (uint32_t i = 0u; i < kCpuSiteCount; ++i) {
                const double site_ms = (double)frame.ticks[i] * 1000.0 / freq;
                avg_ms[i] += site_ms;
                if (site_ms > max_ms[i]) {
                  max_ms[i] = site_ms;
                }
                calls_per_frame[i] += (double)frame.calls[i];
                const double call_us = (double)frame.max_call[i] * 1000000.0 / freq;
                if (call_us > max_call_us[i]) {
                  max_call_us[i] = call_us;
                }
              }
              frame_time_sum += frame.frame_ticks;
              if (frame.frame_ticks != 0u) {
                ++frame_time_count;
              }
              if (frame.frame_ticks > frame_time_max) {
                frame_time_max = frame.frame_ticks;
              }
            }
            for (uint32_t i = 0u; i < kCpuSiteCount; ++i) {
              avg_ms[i] /= frame_count;
              calls_per_frame[i] /= frame_count;
            }
            std::string report;
            char line[192];
            snprintf(line, sizeof(line), "Senkiseki DLAA CPU profile: last %u frames\n", frames);
            report += line;
            snprintf(line, sizeof(line), "frame time: avg %.3f ms  max %.3f ms\n",
                     (frame_time_count > 0u) ? (double)frame_time_sum * 1000.0 / (freq * (double)frame_time_count) : 0.0,
                     (double)frame_time_max * 1000.0 / freq);
            report += line;
            snprintf(line, sizeof(line), "%-17s %8s %8s %7s %11s\n", "timer", "avg ms", "max ms", "calls/f", "max call us");
            report += line;
            auto append_row = [&](uint32_t site, uint32_t depth) {
              char label[32];
              snprintf(label, sizeof(label), "%*s%s", (int)(depth * 2u), "", kCpuProfileNames[site]);
              char row[192];
              snprintf(row, sizeof(row), "%-17s %8.3f %8.3f %7.1f %11.1f\n", label, avg_ms[site],
                       max_ms[site], calls_per_frame[site], max_call_us[site]);
              report += row;
            };
            // bind-vs is itself a child of draw, so print depth-first.
            auto append_tree = [&](auto&& self, uint32_t site, uint32_t depth) -> void {
              append_row(site, depth);
              double children_avg = 0.0;
              bool has_child = false;
              for (uint32_t child = 0u; child < kCpuSiteCount; ++child) {
                if (kCpuProfileParent[child] != (int8_t)site) continue;
                self(self, child, depth + 1u);
                children_avg += avg_ms[child];
                has_child = true;
              }
              if (!has_child) return;
              const double other_avg = (avg_ms[site] > children_avg) ? (avg_ms[site] - children_avg) : 0.0;
              char other_label[32];
              snprintf(other_label, sizeof(other_label), "%*s(other)", (int)((depth + 1u) * 2u), "");
              snprintf(line, sizeof(line), "%-17s %8.3f %8s %7s %11s\n", other_label, other_avg, "-", "-", "-");
              report += line;
            };
            for (uint32_t site = 0u; site < kCpuSiteCount; ++site) {
              if (kCpuProfileParent[site] >= 0) continue;
              append_tree(append_tree, site, 0u);
            }
            uint64_t total_sum = 0u;
            uint64_t total_max = 0u;
            for (uint32_t f = 0u; f < frames; ++f) {
              uint64_t sum = 0u;
              for (uint32_t i = 0u; i < kCpuSiteCount; ++i) {
                if (kCpuProfileParent[i] < 0) {
                  sum += state.ring[f].ticks[i];
                }
              }
              total_sum += sum;
              if (sum > total_max) {
                total_max = sum;
              }
            }
            snprintf(line, sizeof(line), "%-17s %8.3f %8.3f\n", "total (top level)",
                     (double)total_sum * 1000.0 / (freq * frame_count), (double)total_max * 1000.0 / freq);
            report += line;
            report += "Legend: indented rows are part of their parent. run-dlaa can run inside dof-trigger. present cost is counted in the next frame. Timers add a small overhead of their own.\n";
            ImGui::SetClipboardText(report.c_str());
          }
          if (shader_injection.dlaa_enabled < 1.5f) {
            ImGui::TextDisabled("DLAA mode is off: nothing is recorded");
          } else {
            char overlay[48];
            snprintf(overlay, sizeof(overlay), "%u/%u frames", state.filled, kCpuProfileFrames);
            ImGui::ProgressBar((float)state.filled / (float)kCpuProfileFrames, ImVec2(-1, 0), overlay);
          }
          return false;
        },
        .is_visible = [] { return g_fg_page < 0.5f && g_cpu_profile > 0.5f; },
    },
    new renodx::utils::settings::Setting{
        .key = "DLAAStatus",
        .binding = nullptr,
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .default_value = 0.f,
        .label = "Status",
        .section = "Antialiasing",
        .tooltip = "Live DLAA deployment status: which gate is blocking and which inputs were captured.",
        .on_draw = [] { return DlaaStatusDraw(); },
        .is_visible = [] { return g_fg_page < 0.5f; },
    },
};

static void FgUpdateStatus(DeviceData* d) {
  if (!d) return;
  const bool dlaa_on = shader_injection.dlaa_enabled > 1.5f;
  const int mode = (int)shader_injection.dlaa_hdr_inject;
  const bool composite = (mode == 2) || (mode == 0 && !d->hdr_detected);
  const bool want = g_fg_enabled > 0.5f || g_fg_proxy_spike > 0.5f;
  float code = 0.f;
  if (g_fg_enabled < 0.5f) {
    g_fg_state = 0.f;
  } else if (!dlaa_on) {
    g_fg_state = 1.f;
    code = 2.f;
  } else if (!composite) {
    g_fg_state = 1.f;
    code = 3.f;
  } else if (!d->fg.device) {
    g_fg_state = 2.f;
    code = (float)d->fg.proxy_code;
  } else {
    g_fg_state = 2.f;
    code = 20.f;
  }
  if (!want) {
    g_fg_proxy_state = 0.f;
  } else if (d->fg.device) {
    g_fg_proxy_state = 2.f;
  } else {
    g_fg_proxy_state = d->fg.proxy_code < 0 ? 3.f : 1.f;
  }
  if (code == 0.f && d->fg.proxy_code < 0) code = (float)d->fg.proxy_code;
  if (g_fg_proxy_spike > 0.5f && d->hdr_detected) code = -17.f;
  g_fg_status_code = code;
  g_fg_sl_state = 0.f;
  g_fg_support_state = 0.f;
  g_fg_multiplier = 0.f;
  g_fg_gen_frames = 0.f;
  g_fg_present_fps = 0.f;
}

static void FgPresentTick(reshade::api::device* dev, reshade::api::command_queue* queue,
                          reshade::api::swapchain* swapchain, DeviceData* d) {
  if (!dev || !queue || !swapchain || !d) return;
  auto* fg = &d->fg;
  fg->tick_count++;
  static thread_local std::chrono::steady_clock::time_point last_t{};
  const auto now = std::chrono::steady_clock::now();
  if (last_t.time_since_epoch().count() != 0) {
    const double dt = std::chrono::duration<double, std::milli>(now - last_t).count();
    if (dt > 0.0 && dt < 1000.0) {
      const double inst = 1000.0 / dt;
      fg->fps_ema = fg->fps_ema > 0.0 ? fg->fps_ema * 0.95 + inst * 0.05 : inst;
    }
  }
  last_t = now;
  const bool spike_want = g_fg_proxy_spike > 0.5f;
  const bool hdr_blocks = d->hdr_detected;
  if (spike_want && hdr_blocks && g_fg_log_status > 0.5f) {
    LogThrottled("fg-hdr-block", reshade::log::level::info, 1u, 300u,
                 "[DLAA] FG proxy: spike disabled while HDR mod active");
  }
  fg->spike_on = spike_want && !hdr_blocks;
  if (fg->spike_on && !fg->prev_spike_on) {
    fg->swap_latched = false;
    fg->swap_step = 0;
    fg->hook_install_latched = false;
    fg->hook_fail_count = 0u;
  }
  if (!fg->spike_on && fg->prev_spike_on) {
    fg->hook_fatal = false;
    fg->proxy_pattern = true;
    fg->pattern_ok = 0u;
    senkiseki3::fg::FgProxyTeardown(fg);
  }
  fg->prev_spike_on = fg->spike_on;
  const bool want = g_fg_enabled > 0.5f || spike_want;
  if (want && !fg->device && fg->tick_count - fg->last_ensure_tick >= 60u) {
    fg->last_ensure_tick = fg->tick_count;
    auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
    if (nd) senkiseki3::fg::FgProxyEnsure(nd, fg);
  }
  if (fg->spike_on && fg->device && !fg->hook_fatal) {
    HWND hwnd = (HWND)swapchain->get_hwnd();
    RECT r = {};
    uint32_t cw = 0u, ch = 0u;
    if (hwnd && GetClientRect(hwnd, &r) && r.right > r.left && r.bottom > r.top) {
      cw = (uint32_t)(r.right - r.left);
      ch = (uint32_t)(r.bottom - r.top);
    }
    if (cw >= 64u && ch >= 64u) {
      if (senkiseki3::fg::FgProxySwapEnsure(fg, hwnd, cw, ch)) {
        if (senkiseki3::fg::FgHookEnsure(fg)) senkiseki3::fg::FgHookEvaluateLock(fg);
      } else {
        const int chr = senkiseki3::fg::FgSwapConsume(fg);
        if (chr == 0) {
          char sline[192];
          snprintf(sline, sizeof(sline),
                   "[DLAA] FG proxy: swapchain ready %ux%u factory=%d variant=%d", cw, ch,
                   fg->swap_req_factory, fg->swap_req_variant);
          MotionReportLog(reshade::log::level::info, sline);
        } else if (chr != 1) {
          char eline[192];
          snprintf(eline, sizeof(eline),
                   "[DLAA] FG proxy: swapchain attempt factory=%d variant=%d hr=0x%08X",
                   fg->swap_req_factory, fg->swap_req_variant, (unsigned int)chr);
          MotionReportLog(reshade::log::level::warning, eline);
          fg->swap_step++;
          if (fg->swap_step > 5) {
            fg->swap_latched = true;
            MotionReportLog(reshade::log::level::error,
                            "[DLAA] FG proxy: swap creation latched off until retoggled");
          }
        }
      }
    }
    const reshade::api::resource bb = swapchain->get_current_back_buffer();
    const reshade::api::resource_desc bd = dev->get_resource_desc(bb);
    if (bd.type == reshade::api::resource_type::texture_2d) {
      fg->tick_bb = reinterpret_cast<ID3D11Resource*>(bb.handle);
      fg->tick_fmt = (DXGI_FORMAT)bd.texture.format;
      fg->tick_w = bd.texture.width;
      fg->tick_h = bd.texture.height;
      fg->tick_seq++;
    } else {
      fg->tick_bb = nullptr;
    }
  } else {
    fg->tick_bb = nullptr;
  }
  if (fg->spike_on && fg->device && !fg->game_locked && fg->tick_count % 30u == 0u) {
    const reshade::api::resource bb = swapchain->get_current_back_buffer();
    const reshade::api::resource_desc bd = dev->get_resource_desc(bb);
    const DXGI_FORMAT bfmt = (DXGI_FORMAT)bd.texture.format;
    if (bd.type == reshade::api::resource_type::texture_2d && bd.texture.width >= 64u &&
        bd.texture.height >= 64u && senkiseki3::fg::FgFormatSupported(bfmt)) {
      auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
      auto* pcmd = queue->get_immediate_command_list();
      auto* nctx = pcmd ? reinterpret_cast<ID3D11DeviceContext*>(pcmd->get_native()) : nullptr;
      if (nd && nctx &&
          senkiseki3::fg::FgSharedEnsure(nd, fg, bd.texture.width, bd.texture.height, bfmt)) {
        ID3D11Resource* src = reinterpret_cast<ID3D11Resource*>(bb.handle);
        double ms = 0.0;
        const int rc = senkiseki3::fg::FgSharedTest(nd, nctx, src, fg, &ms);
        if (rc == 0) {
          fg->last_test_ms = ms;
          if (g_fg_log_status > 0.5f && fg->frames_tested % 2u == 0u) {
            char sline[256];
            snprintf(sline, sizeof(sline),
                     "[DLAA] FG proxy: spike frames=%llu test=%.3fms fence=%llu suppressed=%llu proxy=%llu dropped=%llu occluded=%llu %s",
                     (unsigned long long)fg->frames_tested, ms,
                     (unsigned long long)fg->fence_value, (unsigned long long)fg->suppressed,
                     (unsigned long long)fg->proxy_presents, (unsigned long long)fg->dropped,
                     (unsigned long long)fg->occluded, fg->proxy_pattern ? "pattern" : "real");
            MotionReportLog(reshade::log::level::info, sline);
          }
        } else if (rc != fg->last_test_code) {
          char eline[192];
          snprintf(eline, sizeof(eline), "[DLAA] FG proxy: spike test failed code=%d", rc);
          MotionReportLog(reshade::log::level::warning, eline);
        }
        fg->last_test_code = rc;
      }
    } else if (g_fg_log_status > 0.5f) {
      LogThrottled(ThrottleKey("fg-skip", (uint32_t)bd.texture.format, bd.texture.width,
                               bd.texture.height)
                       .c_str(),
                   reshade::log::level::info, 1u, 300u,
                   "[DLAA] FG proxy: spike skipped, backbuffer fmt=%d %ux%u",
                   (int)bd.texture.format, bd.texture.width, bd.texture.height);
    }
  }
  if (fg->tick_count - fg->fps_pub_tick >= 15u) {
    fg->fps_pub_tick = fg->tick_count;
    g_fg_game_fps = (float)fg->fps_ema;
    static thread_local std::chrono::steady_clock::time_point pub_t{};
    static thread_local uint64_t pub_p = 0u;
    if (pub_t.time_since_epoch().count() != 0) {
      const double dt = std::chrono::duration<double, std::milli>(now - pub_t).count();
      if (dt > 0.0)
        g_fg_present_fps = (float)((fg->proxy_presents - pub_p) * 1000.0 / dt);
    }
    pub_t = now;
    pub_p = fg->proxy_presents;
    FgUpdateStatus(d);
  }
}

static thread_local bool in_init_swap = false;

static void OnInitSwapchainFg(reshade::api::swapchain* swapchain, bool resize) {
  (void)resize;
  if (in_init_swap) return;
  if (g_fg_proxy_spike < 0.5f || !swapchain) return;
  auto* dev = swapchain->get_device();
  if (!dev || dev->get_api() != reshade::api::device_api::d3d11) return;
  auto* d = dev->get_private_data<DeviceData>();
  if (!d || d->hdr_detected) return;
  auto* fg = &d->fg;
  if (fg->proxy_swap || fg->hook_fatal || fg->swap_latched) return;
  if (!fg->device) {
    auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
    if (nd) senkiseki3::fg::FgProxyEnsure(nd, fg);
  }
  if (!fg->device) return;
  const reshade::api::resource_desc bbd =
      dev->get_resource_desc(swapchain->get_current_back_buffer());
  if (bbd.type != reshade::api::resource_type::texture_2d) return;
  const uint32_t w = bbd.texture.width;
  const uint32_t h = bbd.texture.height;
  if (w < 64u || h < 64u) return;
  HWND hwnd = (HWND)swapchain->get_hwnd();
  if (!hwnd) return;
  char line[192];
  snprintf(line, sizeof(line), "[DLAA] FG proxy: init_swapchain attempt %ux%u", w, h);
  MotionReportLog(reshade::log::level::info, line);
  in_init_swap = true;
  HRESULT hr = senkiseki3::fg::FgSwapCreateSync(fg, hwnd, w, h, 2, 0);
  in_init_swap = false;
  if (SUCCEEDED(hr) && fg->proxy_swap) {
    snprintf(line, sizeof(line), "[DLAA] FG proxy: swapchain ready %ux%u init-event", w, h);
    MotionReportLog(reshade::log::level::info, line);
  } else {
    snprintf(line, sizeof(line), "[DLAA] FG proxy: init_swapchain attempt hr=0x%08X",
             (unsigned int)hr);
    MotionReportLog(reshade::log::level::warning, line);
  }
}

// ── Draw hook: FXAA pass (0x96BB8CFF) ──
// No shader is replaced anymore: OnBeforeFxaaDraw either lets the game's own
// FXAA run (FXAA mode), or native-copies the current t0 into RTV0 and skips the
// draw (Off/DLAA mode). The FXAA entry is code-less, so nothing is injected.
static bool HdrFinalPathActive(reshade::api::command_list* cmd_list);  // defined below

// ── Final composite -> RTV0 native copy (NO injected shader) ──
// Copies the current PS t0 (the composite, or the DLAA/tonemapped output
// depending on the injection point) into the FXAA output target (RTV0) with a
// native CopyResource, so the FXAA draw can be skipped entirely. Returns true
// when the copy succeeded (caller should skip the draw); false when validation
// failed (caller should let the game's FXAA run instead).
static bool CopyFinalToRtv0(reshade::api::command_list* cmd_list, DeviceData* d) {
  auto* dev = cmd_list->get_device();
  if (!dev) return false;
  auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!cl) return false;

  // Source: the live PS t0 the game bound for this draw.
  ID3D11ShaderResourceView* t0_srv = nullptr;
  cl->PSGetShaderResources(0, 1, &t0_srv);
  if (!t0_srv) return false;
  ID3D11Resource* src = nullptr;
  t0_srv->GetResource(&src);
  if (!src) { t0_srv->Release(); return false; }

  // Destination: the live OM RTV0 (fallback: the tracked FXAA output target).
  ID3D11RenderTargetView* om_rtvs[8] = {};
  ID3D11DepthStencilView* om_dsv = nullptr;
  UINT om_num = 0;
  cl->OMGetRenderTargets(8, om_rtvs, &om_dsv);
  ID3D11Resource* dst = nullptr;
  if (om_num >= 1 && om_rtvs[0]) om_rtvs[0]->GetResource(&dst);
  if (!dst && d && d->captured_rtv0_res.handle)
    dst = reinterpret_cast<ID3D11Resource*>(d->captured_rtv0_res.handle);
  if (!dst) {
    if (src) src->Release();
    if (t0_srv) t0_srv->Release();
    for (UINT i = 0; i < om_num; ++i) if (om_rtvs[i]) om_rtvs[i]->Release();
    if (om_dsv) om_dsv->Release();
    return false;
  }

  bool ok = false;
  if (src == dst) {
    ok = true;  // already the target — nothing to copy
  } else {
    D3D11_TEXTURE2D_DESC sd = {}, dd = {};
    ID3D11Texture2D* st = nullptr;
    ID3D11Texture2D* dt = nullptr;
    if (SUCCEEDED(src->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&st)) &&
        SUCCEEDED(dst->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&dt))) {
      st->GetDesc(&sd);
      dt->GetDesc(&dd);
      if (sd.SampleDesc.Count == 1 && dd.SampleDesc.Count == 1 &&
          sd.Width == dd.Width && sd.Height == dd.Height &&
          sd.Format == dd.Format &&
          sd.MipLevels == dd.MipLevels && sd.ArraySize == dd.ArraySize) {
        // Unbind the source SRV and the OM render targets so CopyResource has
        // no in-flight hazards, then restore the state the game set for this
        // draw (the next pass rebinds whatever it needs either way).
        ID3D11ShaderResourceView* null_srv = nullptr;
        cl->PSSetShaderResources(0, 1, &null_srv);
        cl->OMSetRenderTargets(0, nullptr, nullptr);
        cl->CopyResource(dst, src);
        cl->OMSetRenderTargets(om_num, om_rtvs, om_dsv);
        cl->PSSetShaderResources(0, 1, &t0_srv);
        ok = true;
      }
    }
    if (st) st->Release();
    if (dt) dt->Release();
  }

  if (src) src->Release();
  if (t0_srv) t0_srv->Release();
  for (UINT i = 0; i < om_num; ++i) if (om_rtvs[i]) om_rtvs[i]->Release();
  if (om_dsv) om_dsv->Release();
  return ok;
}

static bool OnBeforeFxaaDraw(reshade::api::command_list* cmd_list) {
  auto* dev = cmd_list->get_device();
  auto* d = dev ? dev->get_private_data<DeviceData>() : nullptr;

  // AA=Off: passthrough — native-copy the composite (t0) into RTV0 and skip the
  // game's FXAA draw (no injected shader).
  if (shader_injection.dlaa_enabled < 0.5f)
    return !CopyFinalToRtv0(cmd_list, d);

  // AA=FXAA: run the game's ORIGINAL FXAA — no replacement, no injection.
  if (shader_injection.dlaa_enabled < 1.5f)
    return true;

  if (d) ++d->dlaa_diag.fxaa_entry;

  // AA=DLAA: run DLSS (unless the pre-tone-map final_blending draw already ran
  // it this frame), then get the DLAA'd image to the screen. Without the HDR
  // mod that is a native copy into RTV0 with the FXAA draw skipped; with the
  // HDR mod the FXAA draw must run (it writes the backbuffer the HDR swapchain
  // proxy presents), so it runs on the DLAA'd composite instead.
  if (HdrFinalPathActive(cmd_list)) {
    if (d && d->dlaa_ran_this_frame) {
      // DLSS ran at final_blending; the HDR mod's final_blending then tone-mapped
      // the DLAA output into the composite (t0). Copy that out.
      return !CopyFinalToRtv0(cmd_list, d);
    }
    // Fallback: no final_blending draw ran DLSS this frame (e.g. a final variant
    // we don't hook) — run DLSS here on the composite as before.
  }
  if (d) d->dlaa_diag.last_deploy_entry = 2u;
  RunDLAA(cmd_list, 0u);
  if (d && d->hdr_detected) return true;
  return !CopyFinalToRtv0(cmd_list, d);
}

// ── HDR pre-tone-map path (DLAAHdrInject) ──
// Runs DLAA at the FINAL_BLENDING draw instead of FXAA. The live PS t0 at that
// draw is the game's UNTONEMAPPED raw scene (final_blending's ColorBuffer) —
// DLSS processes it and RunDLAA rebinds t0 to the DLSS output, so the HDR mod's
// OWN final_blending (which runs right after this on_draw) tone maps the DLAA'd
// image. No renodx/HDR settings are read or replicated: if the HDR mod author
// changes the tone map or nits, we never know or care.
static bool HdrFinalPathActive(reshade::api::command_list* cmd_list) {
  // Re-check the module every call in ALL modes so addon load order cannot lock
  // a stale HDR-detected flag for the session. The Composite path needs this to
  // keep the DLSS output in float (HDR mod's unclamped post chain).
  auto* dev = cmd_list ? cmd_list->get_device() : nullptr;
  auto* d = dev ? dev->get_private_data<DeviceData>() : nullptr;
  if (d) {
    const bool detected = GetModuleHandleA("renodx-senkiseki.addon64") != nullptr;
    if (detected != d->hdr_detected) {
      d->hdr_detected = detected;
      MotionReportLog(reshade::log::level::info,
                      detected ? "[DLAA] HDR mod detected (late): renodx-senkiseki.addon64"
                               : "[DLAA] HDR mod unloaded");
    }
  }
  const int mode = (int)shader_injection.dlaa_hdr_inject;
  if (mode == 1) return true;   // Force Pre-ToneMap
  if (mode == 2) return false;  // Force Composite
  return d && d->hdr_detected;
}

// Capture the Pre-ToneMap DOF-resolve trigger inputs from the final's live PS
// bindings, BEFORE any t0 replacement: t0 = raw scene color, t3 = FocusBuffer
// (when present, full-res and not a depth format). The next frame's first
// post-scene draw that reads t0 runs the DLSS eval (MaybeRunDofProducerDlaa).
static void CaptureDofProducerRefs(reshade::api::command_list* cmd_list, DeviceData* d) {
  if (!cmd_list || !d) return;
  auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  if (!cl) return;
  ID3D11ShaderResourceView* srvs[6] = {};
  cl->PSGetShaderResources(0, 6, srvs);
  ID3D11Resource* scene_res = nullptr;
  if (srvs[0]) {
    srvs[0]->GetResource(&scene_res);
  }
  // If t0 already holds our NGX output, the early eval ran on this very draw
  // (no DOF chain read the scene first): keep the previous frame's capture.
  if (scene_res && senkiseki3::dlss::ngx.output_texture &&
      scene_res == senkiseki3::dlss::ngx.output_texture.Get()) {
    scene_res->Release();
    for (UINT i = 0; i < 6u; ++i) {
      if (srvs[i]) {
        srvs[i]->Release();
      }
    }
    return;
  }
  d->dof_scene_res = {};
  d->dof_focus_res = {};
  if (scene_res) {
    D3D11_TEXTURE2D_DESC td = {};
    static_cast<ID3D11Texture2D*>(scene_res)->GetDesc(&td);
    if (td.Width != 0u)
      d->dof_scene_res.handle = reinterpret_cast<uintptr_t>(scene_res);
    scene_res->Release();
  }
  if (srvs[3]) {
    ID3D11Resource* res = nullptr;
    srvs[3]->GetResource(&res);
    if (res) {
      D3D11_TEXTURE2D_DESC td = {};
      static_cast<ID3D11Texture2D*>(res)->GetDesc(&td);
      if (td.Width == (UINT)d->viewport_w && td.Height == (UINT)d->viewport_h) {
        const int fmt = (int)td.Format;
        const bool depth = fmt == 40 || fmt == 44 || fmt == 45 || fmt == 46 ||
                           fmt == 41 || fmt == 53 || fmt == 54 || fmt == 56;
        if (!depth) d->dof_focus_res.handle = reinterpret_cast<uintptr_t>(res);
      }
      res->Release();
    }
  }
  for (UINT i = 0; i < 6u; ++i) if (srvs[i]) srvs[i]->Release();
}

static bool OnBeforeFinalBlendingDraw(reshade::api::command_list* cmd_list) {
  if (shader_injection.dlaa_enabled < 1.5f) return true;  // DLAA only (mode 2)
  auto* dev = cmd_list->get_device();
  auto* d = dev ? dev->get_private_data<DeviceData>() : nullptr;
  if (!d) return true;
  if (!HdrFinalPathActive(cmd_list)) return true;          // pre-tone-map path off
  // Capture the DOF-resolve trigger inputs before any t0 replacement.
  CaptureDofProducerRefs(cmd_list, d);
  ++d->dlaa_diag.final_entry;
  if (d->dlaa_ran_at_dof_producer) {
    // DLSS already evaluated at the first post-scene reader this frame; feed the
    // resolved scene to the final without a second eval. If the scene was
    // written again after that eval, the DLAA image is stale — use the live t0.
    d->dlaa_diag.last_deploy_entry = 3u;
    if (!d->dof_scene_written_after_dlaa) {
      auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
      if (cl && BindDlaaOutputSrv(cl, 0u)) d->dlaa_ran_this_frame = true;
    }
  } else {
    d->dlaa_diag.last_deploy_entry = 1u;
    d->dlaa_ran_this_frame = RunDLAA(cmd_list, 0u);
  }
  // Feed the DOF blend the stabilized depth instead of the jittered one. Only
  // when the final's t1 is the captured depth (other finals use t1 differently).
  if (d->dof_depth_ready_this_frame) {
    auto* cl = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
    ID3D11ShaderResourceView* final_t1 = nullptr;
    if (cl) {
      cl->PSGetShaderResources(1, 1, &final_t1);
    }
    if (final_t1) {
      ID3D11Resource* t1_res = nullptr;
      final_t1->GetResource(&t1_res);
      if (t1_res && reinterpret_cast<uintptr_t>(t1_res) == d->captured_depth_res.handle) {
        cl->PSSetShaderResources(1, 1, &d->dof_depth_srv[d->dof_depth_write_index]);
      }
      if (t1_res) {
        t1_res->Release();
      }
      final_t1->Release();
    }
    d->dof_depth_write_index = 1u - d->dof_depth_write_index;
  }
  return true;  // never skip — the HDR mod's final_blending must tone-map t0
}

// All final_blending hashes the HDR mod replaces (CS4 + CS3 variants). DLSS runs
// at these draws so it sees the raw pre-tone-map scene, and the HDR mod's own
// final_blending (running after our on_draw) tone maps the DLSS output.
static constexpr std::array<uint32_t, 138> FINAL_BLENDING_HASHES = {
    // CS4 finals
    0x46A727D9u, 0x2BF0C94Bu, 0x3E08A3A6u, 0x2A8422DEu, 0x49107B8Fu, 0x1C7DCC30u,
    0x3541804Au, 0xFD245ECCu, 0x93DEF816u, 0x0469E6D6u, 0x16DA1605u, 0xC2D07E63u,
    0x1ABB15C9u, 0x228096A4u, 0x2005E90Cu, 0x2F2D2517u, 0x30064E3Du, 0x38B0F676u,
    0x46589838u, 0x4C17DC8Cu, 0x4D291F04u, 0x4E97BECAu, 0x4F6D55D7u, 0x5F75A7B5u,
    0x6417B671u, 0x575568A5u, 0x68F73C03u, 0x71DC9089u, 0x762A5B0Eu, 0x7DD4CB97u,
    0x7E245ADCu, 0x83446FEFu, 0x84648647u, 0x8589D7AFu, 0x8A4275AAu, 0x8F06D84Cu,
    0xA07D8921u, 0x94889944u, 0x9BF2734Cu, 0xA01BCC76u, 0xA20ECB4Bu, 0xA210474Cu,
    0xA4560071u, 0xA6A642ECu, 0xA716393Fu, 0xA7C2CED9u, 0xAC7DDDACu, 0xB1E0A90Du,
    0xB41DEC9Bu, 0xB573287Eu, 0xB59D548Au, 0xB5A7008Bu, 0xB936A99Bu, 0xBB0DEC2Au,
    0xBEE3AF35u, 0xCC00713Eu, 0xCF4D44BCu, 0xD01F775Cu, 0xD0D6FE14u, 0xDA5C467Fu,
    0xDBC91624u, 0xDECB5EF1u, 0xE1D7A2B6u, 0xE65E731Du, 0xEC63410Fu, 0xED6722DCu,
    0xED849BD1u, 0xF0566A0Fu, 0xFCBCF123u,
    // CS3 finals
    0x6B574B6Eu, 0xABF4E009u, 0xB4406452u, 0x95F02C1Du, 0x26217A30u, 0x46DC6C58u,
    0x5A5A4C5Au, 0x322E20D4u, 0x00C4E2A6u, 0x0161438Cu, 0x01E1FF0Fu, 0x02E4863Eu,
    0x0EBE33ECu, 0x11CAE0E6u, 0x1486065Du, 0x160A4895u, 0x167A12F5u, 0x1D403F97u,
    0x1EDECECCu, 0x215168ABu, 0x2594FB2Cu, 0x269DDBDFu, 0x281F2814u, 0x31E727B4u,
    0x3415A1BEu, 0x34EAE8B6u, 0x38BB9A49u, 0x3FB18938u, 0x513CF99Fu, 0x517BF7B2u,
    0x51DB8AC5u, 0x52DBC392u, 0x53B8577Cu, 0x5A1C72D5u, 0x5BBE9F57u, 0x67F0BD68u,
    0x6C550D4Fu, 0x78F1AC05u, 0x884D23A7u, 0x8923A287u, 0x8BDD1E5Du, 0x90180FAFu,
    0x9655B4B2u, 0x97EB039Cu, 0x9B0A1C60u, 0xA4945FF3u, 0xA4D9C6FDu, 0xA671C250u,
    0xA9F09088u, 0xABE9BEE1u, 0xAC84E828u, 0xACFCDFC2u, 0xB32BC083u, 0xB3BF88B3u,
    0xB78778F5u, 0xBA62ACD7u, 0xC2DFA434u, 0xCED8E8A8u, 0xCFF51135u, 0xD7BC302Fu,
    0xD8F91B51u, 0xE0E54773u, 0xE13AAD9Bu, 0xE2FC9C22u, 0xE52B3C27u, 0xE742F2C3u,
    0xEC64A31Au, 0xEFAC375Cu, 0xEFC9A329u,
};

// ── FXAA pass hook (3-way AA toggle) ──
// The FXAA shader (0x96BB8CFF) is NO LONGER replaced — the entry carries no
// code, so the game's ORIGINAL shader runs untouched unless we skip the draw.
// OnBeforeFxaaDraw is the final-composite decision point:
//   Off (0)   -> native-copy t0 (composite) into RTV0 and skip FXAA (passthrough)
//   FXAA (1)  -> return true: the game's original FXAA runs (no injection)
//   DLAA (2)  -> run DLSS (unless the pre-tone-map path already did), then
//                native-copy the DLAA'd image into RTV0 and skip FXAA
// Build the custom-shader table: the FXAA hook + effect-mask + composite
// entries, PLUS every final_blending hash with an on_draw hook that runs DLSS
// on the raw pre-tone-map scene (HDR pre-tone-map path). The final entries
// carry NO replacement code, so the HDR mod's own final_blending replacement is
// used and tone maps the DLSS output.
static renodx::mods::shader::CustomShaders BuildCustomShaders() {
  renodx::mods::shader::CustomShaders cs = {
      {
          // FXAA pass (0x96BB8CFF): HOOK ONLY — no replacement code, so the
          // game's original shader runs unless OnBeforeFxaaDraw skips the draw.
          0x96BB8CFFu,
          renodx::mods::shader::CustomShader{
              .crc32 = 0x96BB8CFFu,
              .on_draw = OnBeforeFxaaDraw,
          },
      },
      // ── Phase E: per-object-motion PSs are NO LONGER hand-replaced ──
      // The 22 char G-buffer PSs (0xFEA2B509, 0x159A34A3, 0x1682CB9B, ...,
      // 0x055CFB63) were removed from custom_shaders: the generic DXBC patcher
      // (OnCreatePipeline -> PatchPerObjectPixelShader) now appends the
      // TEXCOORD5 input + SV_TARGET3 output to ANY G-buffer PS, writing
      // prevNDC+valid-flag to the appended 32-bit motion RTV. No hashes, no
      // per-shader HLSL — same as the VS patcher. (The old boot PS .hlsl files
      // remain on disk as reference but are no longer injected.)
      // Effect PS replacements: write SV_TARGET1 = 1.0 into the appended
      // effect-mask RT (Exclude Effects toggle) so the velocity compute can
      // opt these pixels out of DLAA (invalid-MV -> current-frame fallback).
      CustomShaderEntry(0xD589DF82),  // particle PS (mask writer)
      CustomShaderEntry(0x720FE34C),  // water/particle PS (mask writer)
      CustomShaderEntry(0xC1BF7F2E),  // effect PS (mask writer)
      // (0x728F5ED1 transparent PS is NOT registered: it must stay jittered +
      //  DLAA'd — static world content with correct camera MVs. Excluding it made
      //  the background behind it shake.)
      // Pre-FXAA composite: pure pixel-center passthrough (no UV-shift jitter).
      // The geometry jitter passes through unchanged to the buffer RunDLAA feeds
      // to DLSS.
      CustomShaderEntry(0xE8C7EBA2),
  };
  for (uint32_t h : FINAL_BLENDING_HASHES) {
    if (cs.contains(h)) continue;
    renodx::mods::shader::CustomShader s = {};
    s.crc32 = h;
    s.on_draw = OnBeforeFinalBlendingDraw;
    cs.emplace(h, s);
  }
  return cs;
}

renodx::mods::shader::CustomShaders custom_shaders = BuildCustomShaders();

// Resolve the evidence folder once: <ReShadeBase>/renodx-dev/dump/phaseb/ — the
// SAME absolute base the DevKit uses (renodx::utils::path::GetOutputPath). A
// relative path would resolve against the process CWD, which Steam sets to the
// game ROOT (F:\...\Cold Steel III\) not bin/x64 — that's why the earlier
// dumps never appeared where expected even though patching was happening.
static const std::string& GetPhasebDir() {
  static const std::string dir = [] {
    std::error_code ec;
    auto p = renodx::utils::path::GetOutputSubdirectory("dump") / "phaseb";
    std::filesystem::create_directories(p, ec);  // fopen does NOT create dirs
    return p.string();
  }();
  return dir;
}

// Write a raw shader blob to <ReShadeBase>/renodx-dev/dump/phaseb/ (for
// offline inspection when the GPU TDRs during load before the DevKit flushes).
// Normally gated by DLAAPhaseBDump; focused crash diagnostics can force a dump.
static void WritePhasebDump(uint32_t hash, const void* code, size_t size, const char* suffix, bool force) {
  if (g_phaseb_dump < 0.5f && !force) return;
  if (!code || size == 0u) return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/0x%08X%s.cso", GetPhasebDir().c_str(), hash, suffix);
  static std::mutex focus_mutex;
  static std::unordered_set<std::string> focus_written;
  std::unique_lock focus_lock(focus_mutex, std::defer_lock);
  if (force) {
    focus_lock.lock();
    if (focus_written.contains(path)) return;
  }
  FILE* f = nullptr;
  fopen_s(&f, path, "wb");
  if (f != nullptr) {
    const size_t written = fwrite(code, 1, size, f);
    const bool complete = fclose(f) == 0 && written == size;
    if (force) {
      if (complete) {
        focus_written.emplace(path);
      }
      focus_lock.unlock();
      LogThrottled(ThrottleKey("weapon-shader-dump", hash).c_str(), reshade::log::level::info, 1u, 0u,
                   "[DLAA] rigid shader-dump hash=0x%08X bytes=%zu written=%zu complete=%d path=%s", hash, size, written, static_cast<int>(complete), path);
    }
  } else if (force) {
    focus_lock.unlock();
    LogThrottled(ThrottleKey("weapon-shader-dump-failed", hash).c_str(), reshade::log::level::warning, 1u, 0u,
                 "[DLAA] rigid shader-dump hash=0x%08X result=open-failed path=%s", hash, path);
  }
}

static const std::string& GetPhasewDir() {
  static const std::string dir = [] {
    std::error_code ec;
    auto p = renodx::utils::path::GetOutputSubdirectory("dump") / "phasew";
    std::filesystem::create_directories(p, ec);
    return p.string();
  }();
  return dir;
}

static void WriteItemDump(uint32_t hash, const void* code, size_t size, const char* suffix) {
  if (g_phase_item_dump < 0.5f) return;
  if (!code || size == 0u) return;
  char path[1024];
  snprintf(path, sizeof(path), "%s/0x%08X%s.cso", GetPhasewDir().c_str(), hash, suffix);
  FILE* f = nullptr;
  fopen_s(&f, path, "wb");
  if (f) {
    fwrite(code, 1, size, f);
    fclose(f);
  }
}

// ── Hang watchdog: heartbeat thread ──
// Only runs after a dump toggle is enabled. Writes one line to watchdog.log
// every 250 ms; the render thread keeps `watchdog_progress` stamped at every
// (pipeline patch start/end, draw hook enter/done, present). When the game
// freezes the render thread stops advancing it, so the repeated tail of the
// heartbeat file shows exactly where it stopped.
static std::string WatchdogPath() {
  std::error_code ec;
  auto p = renodx::utils::path::GetOutputSubdirectory("dump") / "phaseb";
  std::filesystem::create_directories(p, ec);
  return (p / "watchdog.log").string();
}

static void WatchdogSet(DeviceData* d, const char* fmt, ...) {
  // The heartbeat file is only written after a dump toggle is enabled, so skip
  // the mutex lock + formatting in normal use.
  if (g_phaseb_dump < 0.5f && g_phase_item_dump < 0.5f) return;
  if (!d || !d->watchdog_running.load()) return;
  char buf[512];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);
  buf[sizeof(buf) - 1u] = '\0';
  std::lock_guard<std::mutex> lock(d->watchdog_mutex);
  strncpy_s(d->watchdog_progress, buf, _TRUNCATE);  // fixed copy — no allocation in lock scope
  d->watchdog_progress[sizeof(d->watchdog_progress) - 1u] = '\0';
}

static void WatchdogStampDraw(reshade::api::command_list* cmd_list, DeviceData* d, const char* tag) {
  // Also skip the per-draw state query when no dump toggle is on.
  if (g_phaseb_dump < 0.5f && g_phase_item_dump < 0.5f) return;
  if (!d || !d->watchdog_running.load()) return;
  uint32_t vh = CurrentVsHash(cmd_list, d);
  uint32_t ph = CurrentPsHash(cmd_list, d);
  WatchdogSet(d, "draw %s vs=0x%08X ps=0x%08X", tag, vh, ph);
}

static void WatchdogStart(DeviceData* d) {
  if (!d || d->watchdog_running.exchange(true)) return;
  const std::string path = WatchdogPath();
  d->watchdog_thread = std::thread([d, path]() {
    while (d->watchdog_running.load()) {
      char prog[512];
      {
        std::lock_guard<std::mutex> lock(d->watchdog_mutex);
        strncpy_s(prog, d->watchdog_progress, _TRUNCATE);  // fixed copy — no allocation
        prog[sizeof(prog) - 1u] = '\0';
      }
      const uint64_t ping = d->watchdog_ping.fetch_add(1u) + 1u;
      if (g_phaseb_dump >= 0.5f || g_phase_item_dump >= 0.5f) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        FILE* f = nullptr;
        fopen_s(&f, path.c_str(), "a");
        if (f) {
          fprintf(f, "t=%lld ping=%llu %s\n", (long long)ms,
                  (unsigned long long)ping, prog);
          fclose(f);
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
  });
}

static void WatchdogStop(DeviceData* d) {
  if (!d) return;
  d->watchdog_running.store(false);
  if (d->watchdog_thread.joinable()) d->watchdog_thread.join();
}

// (All-draw crash-window tracing is implemented in MaybeTraceCrashWindow near
// the draw hooks; per-draw lines are appended there.)

// ── Generic DXBC patcher hook ──
// Runs on create_pipeline. For D3D11 the event fires once per stage
// (CreateVertexShader / CreatePixelShader / CreateInputLayout), each with a
// single shader subobject. We register BEFORE mods::shader::Use so we always
// see the ORIGINAL bytecode: the skip-guard ("hash in custom_shaders") only
// works on originals — after renodx swaps in a hand-written replacement the
// hash no longer matches its key. renodx runs after us, so its own
// replacements still fire for the shaders we skipped.
static bool OnCreatePipeline(
    reshade::api::device* device,
    reshade::api::pipeline_layout layout,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects) {
  if (!device) return false;
  auto* d = device->get_private_data<DeviceData>();
  if (!d) return false;
  // Master toggle. Note: D3D11 caches pipelines, so toggling this ON later
  // won't re-create already-created VSs (a restart is needed after a change).
  if (g_phaseb_enabled < 0.5f) return false;
  // Always patch (not gated by the per-object-motion toggle): D3D11 caches
  // pipelines, so a toggle-on later would never re-create an unpatched VS. An
  // unbound prevVP/prev-bone slot only affects the unused extra output.
  bool changed = false;
  WatchdogSet(d, "create_pipeline n=%u", subobject_count);
  for (uint32_t i = 0; i < subobject_count; ++i) {
    const auto& sub = subobjects[i];
    if (sub.type != reshade::api::pipeline_subobject_type::vertex_shader) continue;
    if (sub.count != 1u) continue;
    auto* desc = static_cast<reshade::api::shader_desc*>(sub.data);
    if (!desc || desc->code_size == 0u) continue;
    const uint32_t hash = renodx::utils::hash::ComputeCRC32(
        static_cast<const uint8_t*>(desc->code), desc->code_size);
    bool focus_vs = g_weapon_motion_debug > 0.5f && (hash == 0x0027063Au || hash == 0x34AA271Fu);
    if (focus_vs) {
      WritePhasebDump(hash, desc->code, desc->code_size, ".focus-vs", true);
    }
    // Skip only when the incoming blob is ALREADY our patched blob (the
    // CreateInputLayout re-fire carries our patched bytecode, whose hash is in
    // patched_vs_new_hashes). A re-creation of the GAME'S ORIGINAL bytecode is
    // ALWAYS patched — D3D11 games create the same VS many times, and the old
    // guard skipped those, leaving unpatched pipelines that most character
    // draws actually bound (no velocity). Hand-replaced shaders (renodx) are
    // skipped too.
    if (d->patched_vs_new_hashes.contains(hash)) continue;
    if (custom_shaders.contains(hash)) continue;

    std::vector<std::byte> blob;
    blob.resize(desc->code_size);
    std::memcpy(blob.data(), desc->code, desc->code_size);
    senkiseki3::dxbc::PatchInfo info;
    uint32_t new_hash = 0u;
    senkiseki3::dxbc::PatchOptions options;
    options.enable_outline = false;
    options.use_game_resources_only = false;
    options.minimal_patch = false;
    options.test_no_output = false;
    options.test_constant_output = false;
    options.jitter_only = false;
    // NOTE: the "RT2 channel" transport (emit_velocity_to_rt2) was an EXPERIMENT
    // and has been REMOVED on purpose — do not re-add it. Per-object velocity is
    // carried by the Phase E carrier (emit_velocity_carrier) — the patched VS
    // writes the raw delta into TEXCOORD10.xy and the patched PS writes it to the
    // appended motion RTV (o3/SV_TARGET3).
    options.emit_velocity_carrier = g_phasee_enabled >= 0.5f;
    // Full-MV A/B: prevClip = prevBone x prevVP (addon cb) so the encoded delta
    // is the COMPLETE screen-space motion (camera + object) — the exact MV DLAA
    // expects, no camera/object decomposition in the compute (which shook the
    // character under the chase-cam cross-term). Restart-gated (read at patch).
    options.velocity_full_mv = g_phaseb_vel_full_mv >= 0.5f;
    // Phase W category toggles (restart-gated, read at shader patch time).
    options.rigid_weapons = g_phase_rigid_weapons >= 0.5f;
    options.rigid_items = g_phase_rigid_items >= 0.5f;
    // Skinned VS first (Phase B). A RIGID character-path VS (weapon/accessory,
    // no blend indices) falls through to the rigid patcher (Phase W).
    if (!senkiseki3::dxbc::PatchSkinnedVertexShader(blob, &new_hash, &info, options)) {
      if (!senkiseki3::dxbc::PatchRigidVertexShader(blob, &new_hash, &info, options)) continue;
    }
    if (new_hash == 0u || new_hash == hash) continue;
    if (!focus_vs && g_weapon_motion_debug > 0.5f && (new_hash == 0x0027063Au || new_hash == 0x34AA271Fu)) {
      focus_vs = true;
      WritePhasebDump(hash, desc->code, desc->code_size, ".focus-vs", true);
    }

    // Evidence capture (DLAAPhaseBDump on): original + patched blobs, written
    // BEFORE the driver sees them so a TDR can't lose the evidence.
    WritePhasebDump(hash, desc->code, desc->code_size, "");
    WritePhasebDump(new_hash, blob.data(), blob.size(), ".patched");
    if (focus_vs) {
      WritePhasebDump(new_hash, blob.data(), blob.size(), ".focus-vs.patched", true);
    }
    if (info.rigid_is_item) {
      WriteItemDump(hash, desc->code, desc->code_size, "");
      WriteItemDump(new_hash, blob.data(), blob.size(), ".patched");
    }

    desc->code = malloc(blob.size());
    if (!desc->code) continue;
    std::memcpy(const_cast<void*>(desc->code), blob.data(), blob.size());
    desc->code_size = blob.size();

    DeviceData::PatchedVsInfo pvi;
    pvi.new_hash = new_hash;
    pvi.prev_vp_cb_slot = info.prev_vp_cb_slot;
    pvi.prev_bone_t_slot = info.prev_bone_t_slot;
    pvi.texcoord_index = info.texcoord_index;
    pvi.output_reg = info.output_reg;
    pvi.bone_game_slot = info.bone_game_slot;
    pvi.emits_velocity = info.velocity_emitted;
    pvi.prev_world_cb_slot = info.prev_world_cb_slot;
    pvi.world_cb_element = info.world_cb_element;
    pvi.is_rigid = info.rigid_patch;
    pvi.is_rigid_item = info.rigid_is_item;
    // Key by BOTH hashes so the draw-time lookup matches whichever identity
    // GetCurrentVertexShaderHash reports (renodx tracks the original for a
    // replaced pipeline). Skip-guard records only the patched blob hash.
    d->patched_vs_by_hash[hash] = pvi;      // original
    d->patched_vs_by_hash[new_hash] = pvi;  // patched
    d->patched_vs_new_hashes.insert(new_hash);
    changed = true;

    char buf[224];
    if (info.rigid_patch) {
      snprintf(buf, sizeof(buf),
               "[DLAA] phaseW: patched RIGID VS 0x%08X -> 0x%08X (%u B) cbWorld%u cbVP%u world@c%u tex10=o%u",
               hash, new_hash, (uint32_t)blob.size(), info.prev_world_cb_slot,
               info.prev_vp_cb_slot, info.world_cb_element, info.tex10_out_reg);
    } else {
      snprintf(buf, sizeof(buf),
               "[DLAA] phaseB: patched VS 0x%08X -> 0x%08X (%u B) cb%u t%u TEXCOORD%u o%u outline=%d",
               hash, new_hash, (uint32_t)blob.size(), info.prev_vp_cb_slot,
               info.prev_bone_t_slot, info.texcoord_index, info.output_reg,
               (int)info.outline_applied);
    }
    MotionReportLog(reshade::log::level::info, buf);
    WatchdogSet(d, "create_pipeline patch VS 0x%08X -> 0x%08X", hash, new_hash);
  }

  // ── Phase E: generic per-object-motion PS patcher (MASTER-GATED OFF) ──
  // Runs on the pixel_shader subobject (create_pipeline fires once per stage).
  // It appends only the dedicated SV_TARGET output and reuses the PS's existing
  // TEXCOORD10 input; no new VS/PS semantic linkage is introduced. Skip-guard:
  // hand-replaced shaders (effect masks, FXAA, composite) and already-patched
  // hashes.
  //
  // Phase E remains opt-in while the driver compatibility is tested.
  if (g_phasee_enabled >= 0.5f) {
  for (uint32_t i = 0; i < subobject_count; ++i) {
    const auto& sub = subobjects[i];
    if (sub.type != reshade::api::pipeline_subobject_type::pixel_shader) continue;
    if (sub.count != 1u) continue;
    auto* desc = static_cast<reshade::api::shader_desc*>(sub.data);
    if (!desc || desc->code_size == 0u) continue;
    const uint32_t hash = renodx::utils::hash::ComputeCRC32(
        static_cast<const uint8_t*>(desc->code), desc->code_size);
    if (d->phasee_ps_candidates.contains(hash)) continue;
    if (custom_shaders.contains(hash)) continue;

    std::vector<std::byte> blob(desc->code_size);
    std::memcpy(blob.data(), desc->code, desc->code_size);
    // Classify and retain original bytecode only. Do NOT replace it here: the
    // same PS can be used by unrelated VSs, and an unbound injected output is
    // enough to fault this driver. The native patched twin is created only at
    // a draw that proves the full VS + PS + OM contract.
    if (!senkiseki3::dxbc::IsStrictPhaseECarrierPixelShader(blob)) continue;
    auto [it, inserted] = d->phasee_ps_candidates.try_emplace(hash);
    if (!inserted) continue;
    it->second.original_bytecode = std::move(blob);
    if (shader_injection.dlaa_phaseb_debug_logging > 0.5f) {
      char buf[128];
      snprintf(buf, sizeof(buf), "[DLAA] phaseE: staged generic PS 0x%08X (%u B)",
               hash, (uint32_t)it->second.original_bytecode.size());
      MotionReportLog(reshade::log::level::info, buf);
    }
    WatchdogSet(d, "create_pipeline phaseE staged PS 0x%08X", hash);
  }
  } else if (shader_injection.dlaa_debug_logging > 0.5f) {
    static bool phasee_off_logged = false;
    if (!phasee_off_logged) {
      phasee_off_logged = true;
      MotionReportLog(reshade::log::level::info,
                      "[DLAA] Phase E PS patcher DISABLED (default) — no per-object MVs.");
    }
  }
  WatchdogSet(d, "create_pipeline done");
  return changed;
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "Senkiseki DLAA";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION =
    "NVIDIA DLAA for Senkiseki3. Requires nvngx_dlss.dll.";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;
      renodx::utils::dlss::debug::UseTaggedResources(fdw_reason);
      renodx::utils::settings::use_presets = false;
      renodx::mods::shader::force_pipeline_cloning = true;
      renodx::mods::shader::allow_multiple_push_constants = true;
      renodx::mods::shader::expected_constant_buffer_index = 13;
      renodx::mods::shader::expected_constant_buffer_space = 0;

      reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
      reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptorsCapture);
      reshade::register_event<reshade::addon_event::update_buffer_region>(OnUpdateBufferRegion);
      reshade::register_event<reshade::addon_event::map_buffer_region>(OnMapBufferRegionProbe);
      reshade::register_event<reshade::addon_event::unmap_buffer_region>(OnUnmapBufferRegion);
      // OPT 13 / OPT 10-12-14 cache invalidation events.
      reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipelinePsTrack);
      reshade::register_event<reshade::addon_event::destroy_resource_view>(OnDestroyResourceView);
      reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
      // OPT 8: alternate VP write paths into tracked _Globals buffers.
      reshade::register_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegionInvalidate);
      reshade::register_event<reshade::addon_event::copy_resource>(OnCopyResourceInvalidate);
      reshade::register_event<reshade::addon_event::draw>(OnDrawMaskHook);
      reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawMaskHookIndexed);
      // Phase B: generic skinned-VS DXBC patcher. Registered BEFORE
      // renodx::mods::shader::Use below so we see the ORIGINAL bytecode (the
      // skip-guard relies on it — after renodx swaps in a replacement the hash
      // no longer matches custom_shaders' keys).
      reshade::register_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
      reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchainFg);

      reshade::register_event<reshade::addon_event::present>(
          [](reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
             const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
        auto* dev = swapchain->get_device();
        if (!dev) return;
        CpuProfileEndFrame();
        ScopedCpuTimer cpu_site(kCpuPresent);
        // Always track output resolution for depth validation
        auto* d = dev->get_private_data<DeviceData>();
        if (d) {
          WatchdogSet(d, "present f=%u", d->frame_index);
          // Measure frame time for DLSS InFrameTimeDeltaInMsec (motion-speed scaling).
          const auto now = std::chrono::steady_clock::now();
          if (d->last_present_time.time_since_epoch().count() != 0) {
            const double dt_ms = std::chrono::duration<double, std::milli>(
                now - d->last_present_time).count();
            senkiseki3::dlss::dlss_frame_time_delta_ms = (float)dt_ms;
          }
          d->last_present_time = now;
          reshade::api::resource_desc bbd = dev->get_resource_desc(swapchain->get_current_back_buffer());
          d->swapchain_w = (float)bbd.texture.width;
          d->swapchain_h = (float)bbd.texture.height;
          // Reset the per-frame depth-source preference (captures happen during the
          // next frame, before RunDLAA at FXAA).
          d->depth_primary_captured = false;
          // Effect mask is cleared at the first effect pass each frame.
          d->effect_mask_cleared_this_frame = false;
          // Per-object motion target cleared at the first char draw each frame.
          d->motion_cleared_this_frame = false;
          // HDR pre-tone-map path: DLSS ran at a final_blending draw this frame?
          d->dlaa_ran_this_frame = false;
          // Pre-ToneMap DOF resolve: DLSS ran at the FocusBuffer producer?
          d->dlaa_ran_at_dof_producer = false;
          d->dof_scene_written_after_dlaa = false;
          d->dof_reads_to_skip = d->dof_reads_before_last_scene_write;
          d->dof_scene_reads_this_frame = 0u;
          d->dof_reads_before_last_scene_write = 0u;
          d->dof_depth_ready_this_frame = false;
          // One present per frame: RunDLAA pairs each eval against this index.
          ++d->present_index;
          // Start the watchdog on the first frame a dump toggle is on; it keeps
          // running until Destroy (joining at present could block for 250 ms).
          if ((g_phaseb_dump >= 0.5f || g_phase_item_dump >= 0.5f) &&
              !d->watchdog_running.load()) {
            WatchdogStart(d);
          }
          // Jitter is computed once per frame at PRESENT time, before the next frame's
          // composite (0xE8C7EBA2) draws. Both the composite UV shift and the NGX jitter
          // offsets then read the SAME stored value -> rendered jitter == reported jitter.
          // (Calling it in RunDLAA caused a 1-frame mismatch: the composite used J_{N-1}
          // while NGX got J_N, so DLSS could never align its temporal history.)
          // Save the previous jitter before computing this frame's sequence value.
          d->prev_jitter_x = d->jitter_x;
          d->prev_jitter_y = d->jitter_y;
          UpdateJitter(d);
          // Phase 0 prev-pose probe: once-per-frame summary (separate toggle).
          Phase0ProbeFrameSummary(d);
          // Phase B: refresh the patched VSs' prevVP cbuffer with the UNJITTERED
          // previous-frame ViewProjection. ReadSceneMatrices set
          // shader_injection.prev_view_proj to the CURRENT frame's VP during
          // this frame's scene-CBV capture; the patched VSs read it on the NEXT
          // frame as prevViewProj — exactly matching the hand-patched shaders.
          if (shader_injection.dlaa_per_object_motion >= 0.5f &&
              EnsurePrevVpCb(dev, d) && d->matrices_valid) {
            auto* pcmd = queue->get_immediate_command_list();
            if (pcmd) {
              auto* pctx = reinterpret_cast<ID3D11DeviceContext*>(pcmd->get_native());
              D3D11_MAPPED_SUBRESOURCE m = {};
              if (pctx && SUCCEEDED(pctx->Map(d->prev_vp_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
                std::memcpy(m.pData, shader_injection.prev_view_proj, 64);
                pctx->Unmap(d->prev_vp_cb, 0);
                // Diag: the patched VS re-skins with prevVP from THIS buffer. If
                // the matrix is zero/garbage here, prevNDC is NaN -> the encode
                // clamps to E=0 -> the motion buffer fills with (0,0,0,1) (writes
                // land but decode to noData). Log it once per second.
                if (PhasebDbgActive())
                  LogThrottled("prevvp-content", reshade::log::level::info, 1u, 60u,
                               "[DLAA] prevVP=[%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f|"
                               "%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f]",
                               shader_injection.prev_view_proj[0], shader_injection.prev_view_proj[1],
                               shader_injection.prev_view_proj[2], shader_injection.prev_view_proj[3],
                               shader_injection.prev_view_proj[4], shader_injection.prev_view_proj[5],
                               shader_injection.prev_view_proj[6], shader_injection.prev_view_proj[7],
                               shader_injection.prev_view_proj[8], shader_injection.prev_view_proj[9],
                               shader_injection.prev_view_proj[10], shader_injection.prev_view_proj[11],
                               shader_injection.prev_view_proj[12], shader_injection.prev_view_proj[13],
                               shader_injection.prev_view_proj[14], shader_injection.prev_view_proj[15]);
                // Diag: current frame's ViewProjection, so we can compare prevVP
                // vs curVP (a large difference = stale prevVP -> the per-object
                // delta would carry a camera offset the camera path doesn't).
                if (PhasebDbgActive())
                  LogThrottled("curvp-content", reshade::log::level::info, 1u, 60u,
                               "[DLAA] curVP =[%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f|"
                               "%+.4f,%+.4f,%+.4f,%+.4f|%+.4f,%+.4f,%+.4f,%+.4f]",
                               d->curr_view_proj[0], d->curr_view_proj[1],
                               d->curr_view_proj[2], d->curr_view_proj[3],
                               d->curr_view_proj[4], d->curr_view_proj[5],
                               d->curr_view_proj[6], d->curr_view_proj[7],
                               d->curr_view_proj[8], d->curr_view_proj[9],
                               d->curr_view_proj[10], d->curr_view_proj[11],
                               d->curr_view_proj[12], d->curr_view_proj[13],
                               d->curr_view_proj[14], d->curr_view_proj[15]);
              }
            }
          }
          // Phase D: copy each registered game bone buffer into its prev twin so
          // the next frame's patched VS re-skins with the PREVIOUS frame's bones.
          // Gated by DLAAPerObjectMotion = Prev-Bone (handled inside CapturePrevBones).
          {
            ScopedCpuTimer cpu_prev_bones(kCpuPrevBones);
            {
              auto* pcmd = queue->get_immediate_command_list();
              if (pcmd) CapturePrevBones(pcmd, d);
            }
            // Phase W: promote rigid (weapon) World snapshots (cur -> prev).
            {
              auto* pcmd = queue->get_immediate_command_list();
              if (pcmd) CapturePrevWorlds(pcmd, d);
            }
          }
          // Phase B diagnostic: read back the swapped motion target so the log
          // shows what the velocity compute actually decodes at char pixels.
          {
            auto* pcmd = queue->get_immediate_command_list();
            if (pcmd) MaybeLogMotionBuffer(pcmd, d);
          }
          // Phase B frame-burst diagnostic: per-frame decoded delta at the char.
          {
            auto* pcmd = queue->get_immediate_command_list();
            if (pcmd) MaybeLogMotionFrameBurst(pcmd, d);
          }
          // ── DLAA deployment diagnostics: edge logs + 1 Hz status ──
          {
            auto& diag = d->dlaa_diag;
            const bool aa_dlaa = shader_injection.dlaa_enabled > 1.5f;
            if (aa_dlaa && diag.run_calls == 0u) {
              ++diag.presents_without_entry;
              DlaaDiagSet(d, kDlaaReasonNoEntry,
                          "no RunDLAA call (final=%u fxaa=%u) — the FXAA/final_blending on_draw hook is not firing",
                          diag.final_entry, diag.fxaa_entry);
              if (diag.presents_without_entry == 60u) {
                MotionReportLog(reshade::log::level::warning,
                                "[DLAA] deploy blocked: no entry point for 60 frames — check for "
                                "utils::shader 'Pipeline not found' warnings / an unlisted final pass");
              }
            } else {
              diag.presents_without_entry = 0u;
            }
            const bool edge_allowed = diag.last_reason_log_time.time_since_epoch().count() == 0 ||
                                      now - diag.last_reason_log_time >= std::chrono::seconds(1);
            const bool deploy_now = diag.eval_ok > 0u;
            if (deploy_now != diag.deploy_active) {
              diag.deploy_active = deploy_now;
              if (edge_allowed) {
                diag.last_reason_log_time = now;
                if (deploy_now) {
                  char edge[128];
                  snprintf(edge, sizeof(edge), "[DLAA] deploy ON (entry=%s)",
                           diag.last_deploy_entry == 1u ? "final" :
                           diag.last_deploy_entry == 2u ? "fxaa" : "?");
                  MotionReportLog(reshade::log::level::info, edge);
                } else {
                  char edge[256];
                  snprintf(edge, sizeof(edge), "[DLAA] deploy OFF reason=%s detail=%s",
                           DlaaReasonName(diag.reason), diag.detail);
                  MotionReportLog(reshade::log::level::warning, edge);
                }
              }
            } else if (diag.reason != diag.last_logged_reason && diag.reason != kDlaaReasonOk &&
                       edge_allowed) {
              diag.last_reason_log_time = now;
              char edge[256];
              snprintf(edge, sizeof(edge), "[DLAA] deploy blocked: reason=%s detail=%s",
                       DlaaReasonName(diag.reason), diag.detail);
              MotionReportLog(reshade::log::level::warning, edge);
            }
            diag.last_logged_reason = diag.reason;
            if (shader_injection.dlaa_debug_logging > 0.5f &&
                (diag.last_log_time.time_since_epoch().count() == 0 ||
                 now - diag.last_log_time >= std::chrono::seconds(1))) {
              diag.last_log_time = now;
              DlaaDeployStatusLog(dev, d);
            }
            // Keep last-present copies for the ImGui row, then reset.
            diag.final_entry_last = diag.final_entry;
            diag.dof_entry_last = diag.dof_entry;
            diag.fxaa_entry_last = diag.fxaa_entry;
            diag.run_calls_last = diag.run_calls;
            diag.eval_ok_last = diag.eval_ok;
            diag.eval_fail_last = diag.eval_fail;
            diag.bone_root_cpu_last = diag.bone_root_cpu;
            diag.bone_root_gpu_last = diag.bone_root_gpu;
            diag.final_entry = 0u; diag.dof_entry = 0u; diag.fxaa_entry = 0u;
            diag.run_calls = 0u; diag.eval_ok = 0u; diag.eval_fail = 0u;
            diag.bone_root_cpu = 0u; diag.bone_root_gpu = 0u;
          }
        }
        if (shader_injection.dlaa_enabled < 1.5f) return;  // NGX only in DLAA mode (2)
        if (!senkiseki3::dlss::ngx.initialized && !senkiseki3::dlss::ngx.init_failed) {
          if (shader_injection.dlaa_debug_logging > 0.5f)
            MotionReportLog(reshade::log::level::info, "[DLAA] Attempting NGX init...");
          auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
          bool ok = senkiseki3::dlss::InitDLSS(nd, (uint32_t)d->swapchain_w, (uint32_t)d->swapchain_h);
          if (!ok)
            MotionReportLog(reshade::log::level::error, "[DLAA] NGX init failed");
          else if (shader_injection.dlaa_debug_logging > 0.5f)
            MotionReportLog(reshade::log::level::info, "[DLAA] NGX init succeeded");
        }
        static int fc = 0;
        if (shader_injection.dlaa_debug_logging > 0.5f && (++fc <= 3 || (fc % 300 == 0)))
          MotionReportLog(reshade::log::level::info,
                          (std::string("[DLAA] Present frame ") + std::to_string(fc)).c_str());
        // Per-frame global-jitter summary: _Globals uploads patched vs large
        // buffers mapped this frame — tells us mid-game whether the scene
        // _Globals is uploaded via UpdateSubresource or Map/Unmap.
        if (d && shader_injection.dlaa_debug_logging > 0.5f && fc % 90 == 0) {
          char gbuf[128];
          snprintf(gbuf, sizeof(gbuf), "[DLAA] global: frame %d patched=%u mapped=%u",
                   fc, d->globals_patch_count, d->globals_map_count);
          MotionReportLog(reshade::log::level::info, gbuf);
        }
        if (d) { d->globals_patch_count = 0; d->globals_map_count = 0; }
        // DIAGNOSTIC: how many EvaluateDLSS calls happened in the frame that just
        // presented. Must be 1 — if >1, FXAA/RunDLAA fires multiple times per frame
        // and DLSS's internal frame counter advances faster than the presented frames.
        if (d && shader_injection.dlaa_debug_logging > 0.5f && fc % 30 == 0) {
          char fbuf[128];
          snprintf(fbuf, sizeof(fbuf), "[DLAA] freq f=%u evals=%u",
                   d->frame_index, d->evals_this_frame);
          MotionReportLog(reshade::log::level::info, fbuf);
        }
        if (d) d->evals_this_frame = 0;
        if (d) FgPresentTick(dev, queue, swapchain, d);
      });

      MotionReportLog(reshade::log::level::info, "[Senkiseki3 DLAA] Addon loaded");

      reshade::register_event<reshade::addon_event::init_device>([](reshade::api::device* dev) {
        if (!dev || dev->get_api() != reshade::api::device_api::d3d11) return;
        auto* d = dev->create_private_data<DeviceData>();
        g_dlaa_diag_device = d;
        d->tagged_provider = renodx::utils::dlss::debug::RegisterTaggedResourceProvider(dev, "senkiseki-dlaa");
        if (!d->tagged_provider) {
          reshade::log::message(reshade::log::level::error,
                                "Senkiseki DLAA: could not register diagnostic resources.");
        }
        // HDR-mod detection selects the pre-tone-map injection path in Auto mode.
        d->hdr_detected = GetModuleHandleA("renodx-senkiseki.addon64") != nullptr;
        MotionReportLog(reshade::log::level::info,
                        d->hdr_detected ? "[DLAA] HDR mod detected: renodx-senkiseki.addon64"
                                        : "[DLAA] HDR mod not detected");
        if (g_fg_enabled > 0.5f || g_fg_proxy_spike > 0.5f) {
          auto* nd = reinterpret_cast<ID3D11Device*>(dev->get_native());
          if (nd) senkiseki3::fg::FgProxyEnsure(nd, &d->fg);
        }
        reinterpret_cast<ID3D11Device*>(dev->get_native())->GetImmediateContext(&d->native_immediate_ctx);
      });
      reshade::register_event<reshade::addon_event::destroy_device>([](reshade::api::device* dev) {
        auto* d = dev->get_private_data<DeviceData>();
        if (d) {
          if (g_dlaa_diag_device == d) g_dlaa_diag_device = nullptr;
          if (senkiseki3::fg::g_hook_fg == &d->fg) senkiseki3::fg::g_hook_fg = nullptr;
          senkiseki3::fg::FgProxyRelease(&d->fg);
          if (d->tagged_provider) {
            renodx::utils::dlss::debug::UnregisterTaggedResourceProvider(*d->tagged_provider);
            d->tagged_provider.reset();
          }
          Destroy(dev, d);
          dev->destroy_private_data<DeviceData>();
        }
      });
      break;
    case DLL_PROCESS_DETACH:
      senkiseki3::dlss::ShutdownDLSS();
      reshade::unregister_event<reshade::addon_event::draw>(OnDrawMaskHook);
      reshade::unregister_event<reshade::addon_event::draw_indexed>(OnDrawMaskHookIndexed);
      reshade::unregister_event<reshade::addon_event::map_buffer_region>(OnMapBufferRegionProbe);
      reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(OnUnmapBufferRegion);
      reshade::unregister_event<reshade::addon_event::update_buffer_region>(OnUpdateBufferRegion);
      reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipelinePsTrack);
      reshade::unregister_event<reshade::addon_event::destroy_resource_view>(OnDestroyResourceView);
      reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
      reshade::unregister_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegionInvalidate);
      reshade::unregister_event<reshade::addon_event::copy_resource>(OnCopyResourceInvalidate);
      reshade::unregister_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchainFg);
      renodx::utils::dlss::debug::UseTaggedResources(fdw_reason);
      reshade::unregister_addon(h_module);
      break;
  }
  renodx::utils::settings::Use(fdw_reason, &settings);
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &shader_injection);
  // The tail below runs for EVERY fdw_reason (DLL_THREAD_ATTACH included), so
  // the banner must be gated to process attach — otherwise it prints once per
  // spawned thread and bloats the log (observed: dozens/hundreds of copies
  // from many thread IDs at startup).
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    // Log the Phase B evidence-capture state + resolved dump path so the next
    // run's log CONFIRMS whether DLAAPhaseBDump is actually on and where the
    // files go (the path bug hid this before).
    char ibuf[640];
    snprintf(ibuf, sizeof(ibuf), "[DLAA] phaseB dump=%s enabled=%s outline=%s path=%s",
             g_phaseb_dump >= 0.5f ? "ON" : "OFF",
             g_phaseb_enabled >= 0.5f ? "ON" : "OFF",
             "OFF",
             GetPhasebDir().c_str());
    MotionReportLog(reshade::log::level::info, ibuf);
  }
  return TRUE;
}
