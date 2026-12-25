#pragma once

// WRV M1 backend: owns every WRV D3D11 texture, UAV/SRV, pipeline and CPU cache.
//
// Lifecycle: resources are created lazily on the first observed draw of an active frame and released the moment
// WRV Quality returns to Off (or on device destruction). World-space clipmap resources outlive screen-space ones; a
// change in the internal depth size only recreates wrv_radiance / wrv_debug_tex.
//
// Rules this file obeys:
//   - no mutex is held across a D3D11, ReShade or Win32 call (there are no locks on the render-thread path at all);
//   - Map always uses D3D11_MAP_FLAG_DO_NOT_WAIT and GetData always uses D3D11_ASYNC_GETDATA_DONOTFLUSH;
//   - nothing is ever sized from the swapchain or resolutionScaling_g; screen resources come from the lighting draw's
//     depth SRV dimensions;
//   - tier Off releases 100% of WRV GPU objects.
//
// Static capture is modeled on extended_shadows_diag.hpp: the admission rules are the shared OnInitPipeline
// classification, the cache keys mirror ComputeStaticDirectBaseKey / ComputeStaticIndirectKey, draws are re-issued with
// the game's exact state restored, and deduplication excludes the DSV, array slice and shadow group so a shadow caster is
// voxelized once per frame no matter how many slices/groups the game draws it into.

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <include/reshade.hpp>
#include <embed/shaders.h>

#include "../../../../utils/directx.hpp"
#include "../../../../utils/shader.hpp"
#include "../../world/contract/shader_contract.hpp"
#include "../../world/contract/shader_registry.hpp"
#include "./wrv_capture.hpp"
#include "./wrv_forward.hpp"
#include "./wrv_instance_cull.hpp"
#include "../../capture/capture_budget.hpp"
#include "../../capture/capture_demand.hpp"
#include "../../capture/capture_draw_observer.hpp"
#include "../../capture/capture_scene_lights.hpp"
#include "../../capture/capture_trace.hpp"
#include "./wrv_report.hpp"
#include "./wrv_scene_dump.hpp"
#include "./wrv_static_cache.hpp"
#include "./wrv_types.hpp"
#include "./wrv_voxelize_gs.hpp"

namespace falcom_wrv {
namespace backend {

// Per-frame amortization budget for static voxelizer reissues. A steady camera re-issues nothing because every captured
// key stays valid for the running wave's epoch. After an origin step the current epoch's set is re-queued (M1 has no CPU
// draw bounds, so no narrower invalidation is possible) in waves: a steady wave drains 16 draws / 100k direct triangles
// per frame, a burst wave (first activation, or a teleport of kWrvLampWipeMeters or more) 32 / 200k. Indirect draws have
// no CPU-side triangle count, so they are bounded by their own draw cap instead.
inline constexpr uint32_t kSteadyReissuesPerFrame = 16u;
inline constexpr uint32_t kSteadyIndirectReissuesPerFrame = 8u;
inline constexpr uint64_t kSteadyReissueTrianglesPerFrame = 100000u;
inline constexpr uint32_t kBurstReissuesPerFrame = 24u;
inline constexpr uint32_t kBurstIndirectReissuesPerFrame = 16u;
inline constexpr uint64_t kBurstReissueTrianglesPerFrame = 150000u;
// Upper bound on a wave that still has queued work. A key bakes in constant-buffer and indirect argument offsets, so some
// draws can miss on every frame and never let a clean frame end the wave; without this bound the epoch would stall and
// newly exposed bands would never be recaptured while the camera moves.
inline constexpr uint64_t kRecaptureWaveMaxFrames = 120u;
// Telemetry only: an indirect draw's real triangle count needs a staging readback of its argument buffer, so the report
// charges this estimate per indirect reissue and the caps never use it.
inline constexpr uint64_t kIndirectTriangleEstimate = 6000u;
inline constexpr uint32_t kMaxStaticCacheCapturesPerFrame = 6u;
// The per-frame captured-key map keeps every key's last epoch; only entries this far behind can never be a hit again.
inline constexpr size_t kMaxCapturedEpochEntries = 8192u;
// M2.6 foliage caster learning: both the foliage and the solid draw-identity sets clear on overflow instead of growing.
inline constexpr size_t kMaxFoliagePairEntries = 8192u;
// M3.22 reflection probe fill: fixed per-frame triangle and indirect caps (the probe has no Custom tier to tune them) and
// the frame cap that ends a fill the capture can never make quiet.
inline constexpr uint64_t kProbeTrianglesPerFrame = 200000u;
inline constexpr uint64_t kProbeShadowTrianglesPerFrame = 100000u;
inline constexpr uint32_t kProbeIndirectPerFrame = 128u;
inline constexpr uint64_t kProbeFillMaxFrames = 90u;
inline constexpr uint64_t kRemoteProbeFillMaxFrames = 6u;
// M3.24a: a 1024-texel probe face has 11 mip levels, so the per-level colour views are sized for the largest probe.
inline constexpr uint32_t kProbeColourMipLevels = 11u;
// M3.24d: how long a probe swap cross-fades in the reflection denoiser (about a quarter second at 60 fps), so every probe
// reflection does not change in the one frame the front cube is replaced.
inline constexpr uint64_t kProbeSwapFadeFrames = 16u;

struct WrvBackendState {
  uint32_t tier = 0u;
  uint32_t custom_generation = 0u;
  uint32_t cascade_count = 0u;
  uint32_t grid[3] = {0u, 0u, 0u};
  float voxel_size[kMaxWrvCascades] = {};
  int32_t origin[kMaxWrvCascades][3] = {};
  bool origin_valid[kMaxWrvCascades] = {};
  uint64_t clipmap_epoch = 1u;
  // Epoch the running capture wave has to satisfy. An origin step bumps clipmap_epoch so the next wave re-queues the set,
  // but a wave already draining keeps its own epoch: its captured keys stay valid, so a camera walking does not restart
  // the set from the front every time the origin steps.
  uint64_t capture_wave_epoch = 1u;
  uint64_t vram_bytes = 0u;
  uint64_t frame_index = 0u;
  uint64_t last_seen_frame = std::numeric_limits<uint64_t>::max();
  uint32_t failed_tier = 0u;

  // World-space clipmap.
  ID3D11Texture3D* albedo_tex = nullptr;
  ID3D11ShaderResourceView* albedo_srv = nullptr;
  ID3D11UnorderedAccessView* albedo_uav = nullptr;
  ID3D11Texture3D* normal_tex = nullptr;
  ID3D11ShaderResourceView* normal_srv = nullptr;
  ID3D11UnorderedAccessView* normal_uav = nullptr;
  // M3.10: one R32 word per stacked voxel holding the winning inject key. The key pass fills it every frame, and the
  // inject pass writes a voxel only where the stored key is its own. Optional: without it the inject pass runs with the
  // key test disabled.
  ID3D11Texture3D* inject_key_tex = nullptr;
  ID3D11ShaderResourceView* inject_key_srv = nullptr;
  ID3D11UnorderedAccessView* inject_key_uav = nullptr;
  std::array<ID3D11Texture3D*, kWrvFaceCount> face_tex = {};
  std::array<ID3D11ShaderResourceView*, kWrvFaceCount> face_srv = {};
  std::array<std::array<ID3D11UnorderedAccessView*, kWrvAnisoMipCount>, kWrvFaceCount> face_mip_uav = {};
  // Single-mip view of mip 0: the fused mip dispatch reads mip 0 while writing mips 1 and 2, and a whole-chain SRV would
  // overlap those UAV subresources, which D3D11 rejects.
  std::array<ID3D11ShaderResourceView*, kWrvFaceCount> face_mip0_srv = {};
  std::array<ID3D11Texture3D*, kWrvFaceCount> bounce_tex = {};
  std::array<ID3D11ShaderResourceView*, kWrvFaceCount> bounce_srv = {};
  std::array<ID3D11UnorderedAccessView*, kWrvFaceCount> bounce_uav = {};
  // Aniso mip amortization: cascades whose origin moved this frame (one bit per cascade), C0 + C1 and one rotating far
  // cascade are refreshed every frame; the rest keep their previous mips. aniso_far_cursor walks 1..cascade_count - 2,
  // which the preset branch maps onto the far cascades 2..n-1.
  uint32_t aniso_dirty_mask = 0u;
  uint32_t aniso_far_cursor = 1u;
  ID3D11Buffer* octant_buffer = nullptr;
  ID3D11ShaderResourceView* octant_srv = nullptr;
  ID3D11UnorderedAccessView* octant_raw_uav = nullptr;
  std::array<ID3D11UnorderedAccessView*, 2> octant_clear_uav = {};

  // Screen-space targets, sized strictly from the lighting depth.
  ID3D11Texture2D* radiance_tex = nullptr;
  ID3D11ShaderResourceView* radiance_srv = nullptr;
  ID3D11UnorderedAccessView* radiance_uav = nullptr;
  ID3D11Texture2D* debug_tex = nullptr;
  ID3D11ShaderResourceView* debug_srv = nullptr;
  ID3D11UnorderedAccessView* debug_uav = nullptr;
  ID3D11Texture2D* dummy_tex = nullptr;
  ID3D11RenderTargetView* dummy_rtv = nullptr;
  uint32_t screen_w = 0u;
  uint32_t screen_h = 0u;
  uint32_t radiance_w = 0u;
  uint32_t radiance_h = 0u;
  uint64_t screen_bytes = 0u;
  uint64_t debug_bytes = 0u;
  // Latched after a failed debug-target allocation so a persistent failure does not retry on every draw. Cleared by
  // ReleaseScreenResources and by turning the debug view off.
  bool debug_target_failed = false;

  // M2.1 diffuse GI + macro AO: the cone pass writes AO's raw target at AO's own resolution and AO runs the slim WRV
  // chain below. Raw cone targets exist for AO only: the GI rows run the SH chain, so no raw GI radiance target exists.
  // Both the target and the chain are released when AO is inactive.
  ID3D11Texture2D* raw_ao_tex = nullptr;
  ID3D11ShaderResourceView* raw_ao_srv = nullptr;
  ID3D11UnorderedAccessView* raw_ao_uav = nullptr;
  uint32_t ao_w = 0u;
  uint32_t ao_h = 0u;
  uint64_t raw_bytes = 0u;
  // Slim WRV AO chain: temporal EMA history (ao, sky, history length, view distance) plus an octahedral normal history,
  // an a-trous ping-pong pair and a full-resolution output that only exists while AO runs at 1/2.
  struct WrvScreenTexture {
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    ID3D11UnorderedAccessView* uav = nullptr;
  };
  std::array<WrvScreenTexture, 2> ao_history = {};
  std::array<WrvScreenTexture, 2> ao_normal = {};
  std::array<WrvScreenTexture, 2> ao_ping = {};
  WrvScreenTexture ao_output = {};
  uint32_t ao_history_index = 0u;
  bool ao_ping_allocated = false;
  bool ao_output_allocated = false;
  uint64_t ao_denoise_bytes = 0u;

  // M2.2 Order-1 SH chain. dn_pyramid holds the packed linear-depth + octahedral-normal depth of the SH domain;
  // sh_pyramid holds the packed Color L1 (3 targets) or Luma L1 (2 targets) coefficients. Every texture is allocated at
  // 1/2 resolution with sh_levels mips and bound through explicit per-mip SRVs and UAVs, because D3D11 rejects an SRV
  // and a UAV that overlap one subresource of the same texture. sh_gi_out is the fused full-resolution result: GI in
  // .rgb and the probe coverage in .a.
  // A texture with explicit single-mip SRVs and UAVs for every level, because D3D11 rejects an SRV and a UAV that
  // overlap one subresource. The SH chains use kWrvShMaxLevels of the slots and the M3.2 depth pyramid uses kWrvHizLevels.
  struct WrvPyramid {
    ID3D11Texture2D* texture = nullptr;
    std::array<ID3D11ShaderResourceView*, kWrvPyramidMaxLevels> srv = {};
    std::array<ID3D11UnorderedAccessView*, kWrvPyramidMaxLevels> uav = {};
  };
  WrvPyramid dn_pyramid = {};
  std::array<WrvPyramid, 3> sh_pyramid = {};
  WrvScreenTexture sh_gi_out = {};
  // M2.6 probe coverage: the cosine-weighted share of the hemisphere the GI trace hit, an R16_FLOAT pyramid on the same
  // mips as sh_pyramid plus, while GI Temporal runs, a two-slot trace-size history that reprojects with the SH targets.
  WrvPyramid sh_coverage = {};
  std::array<WrvPyramid, 2> sh_coverage_history = {};
  // M2.5 SH temporal history: ping-pong SH targets in the active packing plus the guide (distance, history length,
  // octahedral normal). Allocated only while GI Temporal is on and released with the chain.
  std::array<std::array<WrvPyramid, 2>, 3> sh_history = {};
  std::array<WrvScreenTexture, 2> sh_history_guide = {};
  uint32_t sh_history_index = 0u;
  bool sh_history_allocated = false;
  uint32_t sh_w = 0u;
  uint32_t sh_h = 0u;
  uint32_t sh_levels = 0u;
  bool sh_luma_l1 = false;
  uint64_t sh_pyramid_bytes = 0u;
  // Temporal validity per chain: a chain reprojects only into the frame that follows its own last run at the same size.
  struct DenoiseHistory {
    uint64_t frame = std::numeric_limits<uint64_t>::max();
    uint32_t width = 0u;
    uint32_t height = 0u;
    bool luma_l1 = false;
    bool valid = false;
  };
  DenoiseHistory sh_history_state = {};
  DenoiseHistory ao_history_state = {};
  bool gi_temporal_active = false;
  bool ao_temporal_active = false;
  bool isfast_noise_bound = false;

  // M2.8b sky lighting: two 16x16 hemispherical-octahedral captures that ping-pong (a typed UAV cannot be loaded), the
  // resolved map the GI trace reads, and the trace-size openness the Sky Light debug view shows. The captures are cleared
  // on allocation, when the feature turns off and after a loading gap, so a scene change cannot reuse an old sky.
  std::array<WrvScreenTexture, 2> sky_capture = {};
  WrvScreenTexture sky_resolved = {};
  WrvScreenTexture sky_open = {};
  uint32_t sky_index = 0u;
  uint64_t sky_bytes = 0u;
  uint64_t sky_open_bytes = 0u;
  uint64_t sky_last_lighting_frame = std::numeric_limits<uint64_t>::max();
  uint64_t sky_captured_frame = std::numeric_limits<uint64_t>::max();
  // M2.8b: the lighting draw's scene constants copied for the tonemap capture. The game may rewrite its own buffer between
  // the two draws, so the copy is the only source the capture trusts. M3.3 also keeps the frame before the current one in
  // the other slot on the GPU, so the DNSR temporal pass reads the previous view-projection without a CPU readback. Each
  // slot records the frame it was last copied in; a ByteWidth change recreates both slots and drops the tags.
  std::array<ID3D11Buffer*, 2> sky_scene_cb = {};
  std::array<uint64_t, 2> sky_scene_cb_frame = {std::numeric_limits<uint64_t>::max(),
                                                std::numeric_limits<uint64_t>::max()};
  uint32_t sky_scene_cb_index = 0u;
  uint32_t sky_scene_cb_bytes = 0u;
  uint64_t sky_scene_copied_frame = std::numeric_limits<uint64_t>::max();
  uint32_t sky_reset_count = 0u;
  const char* sky_skip_reason = "not run";

  // M3.1 specular reflections: a full-resolution R8G8B8A8 guide, a trace-resolution trace colour + hit distance pair, and
  // full-resolution temporal history + guide ping-pong pairs. The chain is created on the first lighting draw that needs
  // it and released with the other consumer chains when WRV Reflections turns off or the screen size changes.
  ID3D11Texture2D* refl_guide_tex = nullptr;
  ID3D11ShaderResourceView* refl_guide_srv = nullptr;
  ID3D11UnorderedAccessView* refl_guide_uav = nullptr;
  ID3D11Texture2D* refl_trace_tex = nullptr;
  ID3D11ShaderResourceView* refl_trace_srv = nullptr;
  ID3D11UnorderedAccessView* refl_trace_uav = nullptr;
  ID3D11Texture2D* refl_trace_distance_tex = nullptr;
  ID3D11ShaderResourceView* refl_trace_distance_srv = nullptr;
  ID3D11UnorderedAccessView* refl_trace_distance_uav = nullptr;
  std::array<WrvScreenTexture, 2> refl_history = {};
  std::array<WrvScreenTexture, 2> refl_history_guide = {};
  uint32_t refl_history_index = 0u;
  uint32_t refl_w = 0u;
  uint32_t refl_h = 0u;
  uint64_t refl_bytes = 0u;
  DenoiseHistory refl_history_state = {};
  uint32_t refl_env_face = 0u;
  uint32_t refl_env_levels = 0u;
  // M3.7: the environment cube the lighting draw bound, referenced so a later water SSR draw can sample it as water's last
  // miss fallback. Replaced when the game binds another cube and released with the chain.
  ID3D11ShaderResourceView* refl_env_cube_srv = nullptr;
  bool refl_temporal_active = false;
  bool refl_bound = false;
  // True when the last lighting draw of the frame bound t52; OnLightingDrawn clears t52_bound after the draw, so the
  // report cannot read that flag at present.
  bool refl_bound_frame = false;
  // M4.2: the lighting draw's depth/mrt0/motion/environment cube held for OnLightingDrawn's forward reflection trace.
  // Replaced on the next lighting draw and released by ReleaseAll; the scene constants ride the sky_scene_cb copy.
  ID3D11ShaderResourceView* last_depth_srv = nullptr;
  ID3D11ShaderResourceView* last_mrt0_srv = nullptr;
  ID3D11ShaderResourceView* last_motion_srv = nullptr;
  ID3D11ShaderResourceView* last_env_cube_srv = nullptr;
  WrvReflectionCb last_scene_refl_cb = {};
  bool last_scene_refl_cb_valid = false;

  // M3.2 screen-space trace. The depth pyramid is full resolution with kWrvHizLevels explicit levels; the hit colour,
  // hit distance and the (screen-space weight, probe hit) debug source all live at the trace size. The ray list, its
  // append counter and the indirect arguments are one frame of classify output. The scene-colour history is a
  // full-resolution copy of the lit HDR scene the tonemap draw supplied last frame, in the game's own format.
  WrvPyramid hiz = {};
  ID3D11ShaderResourceView* hiz_srv = nullptr;
  uint32_t hiz_levels = 0u;
  ID3D11ShaderResourceView* hiz_mip_srv[kWrvHizLevels] = {};
  WrvScreenTexture ssr_result = {};
  WrvScreenTexture ssr_distance = {};
  WrvScreenTexture refl_source = {};
  // M3.17: the per-pixel world-cache lookup (radiance, weight) at the trace size. It exists only while the Reflection
  // Cache debug view is selected, and its bytes are part of refl_bytes.
  WrvScreenTexture refl_cache_debug = {};
  uint64_t refl_cache_debug_bytes = 0u;
  ID3D11Buffer* ssr_ray_list = nullptr;
  ID3D11ShaderResourceView* ssr_ray_list_srv = nullptr;
  ID3D11UnorderedAccessView* ssr_ray_list_uav = nullptr;
  ID3D11Buffer* ssr_counter = nullptr;
  ID3D11ShaderResourceView* ssr_counter_srv = nullptr;
  ID3D11UnorderedAccessView* ssr_counter_uav = nullptr;
  ID3D11Buffer* ssr_args = nullptr;
  ID3D11UnorderedAccessView* ssr_args_uav = nullptr;
  ID3D11Buffer* ssr_counter_staging = nullptr;
  bool ssr_counter_pending = false;
  uint32_t ssr_ray_count = 0u;
  ID3D11Texture2D* scene_color_tex = nullptr;
  ID3D11ShaderResourceView* scene_color_srv = nullptr;
  DXGI_FORMAT scene_color_format = DXGI_FORMAT_UNKNOWN;
  uint32_t scene_color_w = 0u;
  uint32_t scene_color_h = 0u;
  uint32_t scene_color_mips = 0u;
  uint64_t scene_color_copied_frame = std::numeric_limits<uint64_t>::max();
  uint64_t scene_color_bytes = 0u;
  // M3.8: every tonemap draw's PS t0 this frame, so the gate both captures share can pick the real scene, and the report
  // can name the call it skipped. The resource pointer is only compared inside the frame that recorded it.
  std::array<uint32_t, 4> scene_call_w = {};
  std::array<uint32_t, 4> scene_call_h = {};
  std::array<uint32_t, 4> scene_call_format = {};
  std::array<bool, 4> scene_call_accepted = {};
  uint32_t scene_call_count = 0u;
  uint64_t scene_call_frame = std::numeric_limits<uint64_t>::max();
  std::array<ID3D11Resource*, 4> scene_call_resource = {};
  uint64_t refl_ssr_bytes = 0u;
  bool refl_ssr_active = false;

  // M3.3 AMD reflection denoiser (DNSR). Every target is at the trace resolution; the full-resolution history pair above
  // remains the t52 output. The temporal pass writes the history pair's write slot (M3.10), so that pair is AMD's
  // pre-blur temporal result and the next frame's temporal pass reads it back; spatial doubles as the blur output, and the
  // tile mask / variance masks are one word per 8x8 tile.
  WrvScreenTexture dnsr_spatial = {};
  std::array<WrvScreenTexture, 2> dnsr_history = {};
  std::array<WrvScreenTexture, 2> dnsr_guide = {};
  ID3D11Buffer* dnsr_tile_mask = nullptr;
  ID3D11ShaderResourceView* dnsr_tile_mask_srv = nullptr;
  ID3D11UnorderedAccessView* dnsr_tile_mask_uav = nullptr;
  std::array<ID3D11Buffer*, 2> dnsr_variance = {};
  std::array<ID3D11ShaderResourceView*, 2> dnsr_variance_srv = {};
  std::array<ID3D11UnorderedAccessView*, 2> dnsr_variance_uav = {};
  uint32_t dnsr_history_index = 0u;
  DenoiseHistory dnsr_history_state = {};
  uint32_t refl_denoiser_mode = 0u;
  bool dnsr_ready = false;

  // M3.24g probe thick-hit hole fill. A premultiplied coverage pyramid at the trace size: level 0 holds each texel's
  // contributor weight and colour, the coarser levels box-average that pair, and the apply pass reads the finest level
  // whose tap at a hole carries coverage. The whole-resource SRV lets one binding sample every level.
  WrvPyramid refl_fill = {};
  ID3D11ShaderResourceView* refl_fill_srv = nullptr;
  uint32_t refl_fill_levels = 0u;

  // M3.4/M3.7 water reflections: the t52 image a water SSR draw reads for its water pixels, written at that draw's on_draw
  // from the draw's own depth/mrt at that layer's resolution (Kai's water layer is smaller than the screen). It is owned
  // by the reflection chain and released with it, and recreated when the layer size changes.
  WrvScreenTexture water_refl = {};
  // M3.24h water hole fill: the water-source side channel and the premultiplied coverage pyramid at the water layer size,
  // created and released with water_refl and counted in water_refl_bytes.
  WrvScreenTexture water_source = {};
  WrvPyramid water_fill = {};
  ID3D11ShaderResourceView* water_fill_srv = nullptr;
  uint32_t water_fill_levels = 0u;
  // M3.24m Game Style water temporal pass: two ping-pong rgba16f outputs and two R32F linear-depth textures at the
  // water layer size, created and released with water_refl and counted in water_refl_bytes. The SSR shaders read the
  // output slot the temporal pass wrote this frame; modes 0/1 keep reading water_refl.
  struct WaterTemporalState {
    uint64_t frame = std::numeric_limits<uint64_t>::max();
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t debug_view = 0u;
    bool valid = false;
  };
  std::array<WrvScreenTexture, 2> water_temporal = {};
  std::array<WrvScreenTexture, 2> water_linear_depth = {};
  uint32_t water_temporal_index = 0u;
  WaterTemporalState water_temporal_state = {};
  bool water_temporal_history_valid = false;
  uint32_t water_w = 0u;
  uint32_t water_h = 0u;
  uint64_t water_refl_bytes = 0u;
  bool water_refl_active = false;
  bool water_refl_bound = false;
  std::string water_hook = "none";
  // M3.6: why the water hook did or did not bind this frame ("none" until it runs, "ok", or the first failure's cause).
  std::string water_reason = "none";
  // M3.24p: the half-res Kai forward water Pass-1 wave normal, sized to the Pass-1 RTV[0], released alongside water_refl
  // and counted in water_refl_bytes. draws counts the Pass-1 draws reissued this frame; cleared is the per-frame clear.
  WrvScreenTexture water_wave_normal = {};
  ID3D11RenderTargetView* water_wave_normal_rtv = nullptr;
  uint32_t water_wave_w = 0u;
  uint32_t water_wave_h = 0u;
  uint32_t water_wave_draws = 0u;
  // M3.24q: why no Pass-1 draw was reissued this frame, or "ok" once one was ("none", "no_ps", "rtv#_dsv#",
  // "size_WxH_fmt#").
  std::string water_wave_reason = "none";
  bool water_wave_cleared = false;

  // M3.21 reflection world cache: one structured buffer of uint4 entries (key fingerprint, colour as f16 pairs, last-write
  // frame) at a world-cell hash the write pass fills every frame and the reflection/water lookups read from.
  ID3D11Buffer* refl_cache_buffer = nullptr;
  ID3D11ShaderResourceView* refl_cache_srv = nullptr;
  ID3D11UnorderedAccessView* refl_cache_uav = nullptr;
  uint32_t refl_cache_entries = 0u;
  uint64_t refl_cache_bytes = 0u;
  uint64_t refl_cache_frame = std::numeric_limits<uint64_t>::max();
  std::string refl_cache_reason = "not run";

  // M3.22 reflection probe: two six-face R32_UINT depth cubes (front = the valid one, back = the fill target) captured by
  // replaying the voxelizer's static draws through a probe geometry/pixel shader pair, plus the R8_UNORM dummy render
  // target their viewport needs. front/back swap when a fill completes, so a probe is never read while it is being built.
  std::array<ID3D11Texture2D*, 2> probe_tex = {};
  std::array<ID3D11ShaderResourceView*, 2> probe_srv = {};
  std::array<ID3D11UnorderedAccessView*, 2> probe_uav = {};
  // M3.23b: the lit screen colour of each probe texel's surface, written from the tonemap scene and carried across a fill's
  // swap. Index matches the depth cubes and swaps with them; alpha is 1 once the screen has written that texel.
  // M3.24a: the cube carries a full mip chain rebuilt from mip 0 after every write, so a roughness LOD samples a 2x2 box
  // average of the premultiplied colour. The plain SRV/UAV cover all mips and mip 0; the per-level views rebuild the chain.
  std::array<ID3D11Texture2D*, 2> probe_colour_tex = {};
  std::array<ID3D11RenderTargetView*, 2> probe_colour_rtv = {};
  std::array<ID3D11ShaderResourceView*, 2> probe_colour_srv = {};
  std::array<ID3D11UnorderedAccessView*, 2> probe_colour_uav = {};
  std::array<std::array<ID3D11ShaderResourceView*, kProbeColourMipLevels>, 2> probe_colour_mip_srv = {};
  std::array<std::array<ID3D11UnorderedAccessView*, kProbeColourMipLevels>, 2> probe_colour_mip_uav = {};
  ID3D11ShaderResourceView* probe_remote_depth_srv = nullptr;
  ID3D11UnorderedAccessView* probe_remote_colour_uav = nullptr;
  std::array<ID3D11ShaderResourceView*, kProbeColourMipLevels> probe_remote_colour_mip_srv = {};
  std::array<ID3D11UnorderedAccessView*, kProbeColourMipLevels> probe_remote_colour_mip_uav = {};
  WrvProbeCb probe_cb_snapshot = {};
  std::array<ID3D11Texture2D*, 2> probe_depth_tex = {};
  std::array<ID3D11DepthStencilView*, 2> probe_dsv = {};
  uint32_t probe_colour_mips = 0u;
  ID3D11Texture2D* probe_dummy_tex = nullptr;
  ID3D11RenderTargetView* probe_dummy_rtv = nullptr;
  ID3D11Buffer* probe_cb = nullptr;
  ID3D11GeometryShader* probe_shadow_gs = nullptr;
  ID3D11GeometryShader* probe_camera_gs = nullptr;
  std::array<ID3D11GeometryShader*, 6> probe_camera_uv_gs = {};
  ID3D11DepthStencilState* probe_depth_state = nullptr;
  ID3D11BlendState* probe_blend_state = nullptr;
  ID3D11PixelShader* probe_ps = nullptr;
  ID3D11ComputeShader* probe_seed_cs = nullptr;
  ID3D11ComputeShader* probe_colour_cs = nullptr;
  ID3D11ComputeShader* probe_colour_gather_cs = nullptr;
  ID3D11ComputeShader* probe_colour_mips_cs = nullptr;
  ID3D11ComputeShader* probe_calibrate_accum_cs = nullptr;
  ID3D11ComputeShader* probe_calibrate_apply_cs = nullptr;
  ID3D11ComputeShader* probe_to_cube_cs = nullptr;
  // Global t17 cubemap generated from the active WRV probe colour array + remembered sky.
  ID3D11Texture2D* probe_global_cube_tex = nullptr;
  ID3D11ShaderResourceView* probe_global_cube_srv = nullptr;
  ID3D11UnorderedAccessView* probe_global_cube_uav = nullptr;
  uint32_t probe_global_cube_res = 0u;
  // M3.24h reflecting-floor height probe: optional like the other probe shaders.
  ID3D11ComputeShader* probe_floor_cs = nullptr;
  uint32_t probe_resolution = 0u;
  float probe_range = 0.f;
  std::array<float, 3> probe_front_centre = {};
  std::array<float, 3> probe_back_centre = {};
  std::array<float, 3> probe_front_forward = {0.f, 0.f, 1.f};
  std::array<float, 3> probe_back_forward = {0.f, 0.f, 1.f};
  uint64_t probe_front_swap_frame = 0u;
  bool probe_front_valid = false;
  bool probe_fill_active = false;
  bool probe_swap_ready = false;
  uint64_t probe_swap_ready_frame = 0u;
  bool probe_front_mips_dirty = false;
  bool probe_front_needs_calibration = false;
  uint64_t probe_fill_start_frame = 0u;
  uint32_t probe_generation = 0u;
  uint32_t probe_front_generation = 0u;
  uint32_t probe_back_generation = 0u;
  uint32_t probe_swaps = 0u;
  // M3.24d: the frame the last swap happened on (max until one does), which the reflection denoiser fades the swap over.
  uint64_t probe_swap_frame = std::numeric_limits<uint64_t>::max();
  uint32_t probe_target = 0u;
  uint64_t probe_bytes = 0u;
  std::string probe_reason = "off";
  // M3.23b: the screen-to-probe colour write ran this frame and why it did or did not ("off", "no_probe", "no_shader",
  // "ok", or the shared scene gate's cause).
  uint64_t probe_colour_frame = std::numeric_limits<uint64_t>::max();
  std::string probe_colour_reason = "off";
  // Key -> generation of the probe it was replayed into. A draw whose key already holds the current target's generation is
  // skipped, so a fill visits each caster once even when the game draws it every frame.
  std::unordered_map<uint64_t, uint32_t> probe_captured_generation = {};
  std::unordered_map<uint64_t, uint32_t> probe_remote_captured_generation = {};
  std::unordered_map<uint64_t, uint32_t> probe_trace_geom_generation = {};
  std::unordered_map<uint64_t, uint32_t> probe_trace_remote_geom_generation = {};
  uint32_t probe_frame_captures = 0u;
  uint32_t probe_frame_deferred = 0u;
  uint32_t probe_frame_indirect = 0u;
  uint64_t probe_frame_triangles = 0u;
  uint64_t probe_frame_shadow_triangles = 0u;
  uint64_t probe_total_captures = 0u;
  uint32_t probe_frame_cap_shadow = 0u;
  uint32_t probe_frame_cap_camera = 0u;
  uint32_t probe_frame_cap_indirect = 0u;
  uint32_t probe_frame_miss_new_geom = 0u;
  uint32_t probe_frame_miss_key_churn = 0u;
  uint32_t probe_frame_static_cache_replays = 0u;
  uint64_t probe_frame_raw_tris = 0u;
  // M3.24h reflecting-floor height probe: a two-element RWBuffer<float4> (slot 0 surfaces, slot 1 water), its UAV and the
  // readback staging. The CPU keeps the measured floor height and validity the probe centre anchors above.
  ID3D11Buffer* probe_floor = nullptr;
  ID3D11UnorderedAccessView* probe_floor_uav = nullptr;
  ID3D11Buffer* probe_floor_staging = nullptr;
  bool probe_floor_pending = false;
  float probe_floor_y = 0.f;
  bool probe_floor_valid = false;
  uint32_t probe_floor_surface_count = 0u;
  uint32_t probe_floor_water_count = 0u;
  uint32_t probe_floor_refl_count = 0u;
  uint32_t refl_visible_hold_frames = 30u;
  bool prev_water_refl_active = false;
  uint32_t prev_forward_refl_draws = 0u;
  // Multi-probe history & targeted remote probe state.
  uint32_t probe_extra_slots = 0u;
  std::array<std::array<float, 3>, 4> extra_probe_centres = {};
  std::array<bool, 4> extra_probe_valid = {};
  std::array<uint64_t, 4> extra_probe_frame = {};
  bool probe_fill_is_remote = false;
  bool probe_fill_cache_started = false;
  uint32_t probe_fill_remote_slot = 0u;
  std::array<float, 3> probe_remote_pending_centre = {};
  bool probe_remote_pending = false;
  std::array<float, 3> probe_remote_anchor_cam = {};
  bool probe_remote_anchor_valid = false;
  ID3D11ComputeShader* probe_remote_target_cs = nullptr;
  ID3D11Buffer* probe_remote_accum = nullptr;
  ID3D11UnorderedAccessView* probe_remote_accum_uav = nullptr;
  ID3D11Buffer* probe_calib_accum = nullptr;
  ID3D11UnorderedAccessView* probe_calib_accum_uav = nullptr;
  ID3D11ShaderResourceView* probe_calib_accum_srv = nullptr;
  std::array<ID3D11Buffer*, 2> probe_remote_staging = {};
  std::array<bool, 2> probe_remote_staging_pending = {};
  uint32_t probe_remote_staging_idx = 0u;
  uint64_t probe_remote_last_dispatch_frame = 0u;
  uint64_t static_cache_last_probe_replay_frame = std::numeric_limits<uint64_t>::max();
  uint64_t static_cache_last_voxel_replay_frame = std::numeric_limits<uint64_t>::max();
  ID3D11ComputeShader* static_cache_copy_cs = nullptr;

  // Constant buffers and pipelines.
  ID3D11Buffer* clipmap_cb = nullptr;
  ID3D11Buffer* pass_cb = nullptr;
  ID3D11Buffer* radiance_cb = nullptr;
  ID3D11Buffer* cone_cb = nullptr;
  ID3D11Buffer* ao_denoise_cb = nullptr;
  ID3D11Buffer* sh_cb = nullptr;
  ID3D11Buffer* gi_sh_temporal_cb = nullptr;
  ID3D11Buffer* identity_shadow_cb = nullptr;
  std::array<ID3D11Buffer*, 32> unculled_indirect_args_ring = {};
  uint32_t unculled_indirect_args_next = 0u;
  ID3D11Buffer* lamp_buffer = nullptr;
  ID3D11ShaderResourceView* lamp_srv = nullptr;
  ID3D11Buffer* lamp_staging = nullptr;
  uint32_t lamp_staging_bytes = 0u;  // Capacity high-water mark of the staging copy of the lamp buffer.
  uint32_t lamp_copied_bytes = 0u;   // ByteWidth of the last successful copy, i.e. the valid prefix in staging.
  uint64_t shared_lights_version = 0u;
  // M2.5 lamp check: dynamicLights_g and lightIndices_g copied on the same lighting draw, polled non-blocking. Both
  // staging buffers are capped at 16 MB by the check itself.
  ID3D11Buffer* lamp_check_lights_staging = nullptr;
  ID3D11Buffer* lamp_check_tiles_staging = nullptr;
  uint32_t lamp_check_lights_capacity = 0u;
  uint32_t lamp_check_tiles_capacity = 0u;
  uint32_t lamp_check_lights_bytes = 0u;
  uint32_t lamp_check_tiles_bytes = 0u;
  bool lamp_check_pending = false;
  uint64_t lamp_check_frame = 0u;
  WrvLampCheck lamp_check = {};
  ID3D11Buffer* octant_staging = nullptr;
  ID3D11GeometryShader* voxelize_shadow_gs = nullptr;
  ID3D11GeometryShader* voxelize_camera_gs = nullptr;
  ID3D11PixelShader* voxelize_ps = nullptr;
  ID3D11ComputeShader* radiance_cs = nullptr;
  ID3D11ComputeShader* clear_cs = nullptr;
  ID3D11ComputeShader* inject_cs = nullptr;
  // M3.10 deterministic inject: the key pass runs before inject. Null when it failed to create; inject then runs with the
  // key test disabled.
  ID3D11ComputeShader* inject_key_cs = nullptr;
  ID3D11ComputeShader* relight_cs = nullptr;
  // M3.9 voxel temporal blend variants of inject and relight. Null when D3D11 typed UAV loads are unavailable or the
  // variant failed to create; the direct-write pair above stays bound in that case.
  ID3D11ComputeShader* inject_blend_cs = nullptr;
  ID3D11ComputeShader* relight_blend_cs = nullptr;
  bool typed_uav_load = false;
  bool voxel_blend_active = false;
  ID3D11ComputeShader* aniso_cs = nullptr;
  ID3D11ComputeShader* debug_cs = nullptr;
  ID3D11ComputeShader* diffuse_ao_cs = nullptr;
  ID3D11ComputeShader* ao_denoise_cs = nullptr;
  ID3D11ComputeShader* ao_filter_cs = nullptr;
  ID3D11ComputeShader* ao_upsample_cs = nullptr;
  ID3D11ComputeShader* gi_dn_cs = nullptr;
  ID3D11ComputeShader* gi_sh_trace_cs = nullptr;
  ID3D11ComputeShader* gi_sh_temporal_cs = nullptr;
  ID3D11ComputeShader* gi_sh_upsample_cs = nullptr;
  ID3D11ComputeShader* gi_sh_eval_cs = nullptr;
  ID3D11ComputeShader* sky_capture_cs = nullptr;
  ID3D11ComputeShader* sky_resolve_cs = nullptr;
  // M3.1 reflection passes and their b10 constants.
  ID3D11ComputeShader* refl_guide_cs = nullptr;
  ID3D11ComputeShader* refl_trace_cs = nullptr;
  ID3D11ComputeShader* refl_resolve_cs = nullptr;
  // M3.2 screen-space trace passes.
  ID3D11ComputeShader* hiz_cs = nullptr;
  ID3D11ComputeShader* ssr_classify_cs = nullptr;
  ID3D11ComputeShader* ssr_args_cs = nullptr;
  ID3D11ComputeShader* ssr_intersect_cs = nullptr;
  // M3.3 reflection denoiser passes.
  ID3D11ComputeShader* dnsr_spatial_cs = nullptr;
  ID3D11ComputeShader* dnsr_temporal_cs = nullptr;
  ID3D11ComputeShader* dnsr_blur_cs = nullptr;
  // M3.4 water trace.
  ID3D11ComputeShader* water_trace_cs = nullptr;
  // M4.2 forward t17 reflection trace. Optional like the probe path, so a failure leaves forward draws on the cube.
  ID3D11ComputeShader* forward_trace_cs = nullptr;
  ID3D11ComputeShader* forward_filter_cs = nullptr;
  ID3D11ComputeShader* forward_temporal_cs = nullptr;
  // M3.24p Kai water wave normal reissue: optional like the probe shaders, so a failure leaves the wave texture unused.
  ID3D11PixelShader* water_wave_normal_ps = nullptr;
  ID3D11DepthStencilState* water_wave_depth_le = nullptr;
  ID3D11DepthStencilState* water_wave_depth_ge = nullptr;
  // M3.24h water probe thick-hit hole fill. The apply pass loads and rewrites the RGBA16F water result through its UAV,
  // so it is only created when typed UAV loads are available.
  ID3D11ComputeShader* water_fill_seed_cs = nullptr;
  ID3D11ComputeShader* water_fill_apply_cs = nullptr;
  // M3.24m water Game Style temporal blend; optional like the hole fill, so a failure only skips the temporal blend.
  ID3D11ComputeShader* water_temporal_cs = nullptr;
  // M3.24g probe thick-hit hole fill. The apply pass loads and rewrites the RGBA16F trace through its UAV, so it is only
  // created when typed UAV loads are available; the seed and mip passes never need them.
  ID3D11ComputeShader* refl_fill_seed_cs = nullptr;
  ID3D11ComputeShader* refl_fill_mips_cs = nullptr;
  ID3D11ComputeShader* refl_fill_apply_cs = nullptr;
  // M3.21 world-cache write. Optional: a failure disables the cache, never WRV.
  ID3D11ComputeShader* refl_cache_write_cs = nullptr;
  ID3D11Buffer* reflection_cb = nullptr;
  ID3D11RasterizerState* voxel_rasterizer = nullptr;
  ID3D11DepthStencilState* voxel_depth_state = nullptr;
  ID3D11BlendState* voxel_blend_state = nullptr;
  ID3D11SamplerState* point_sampler = nullptr;
  ID3D11SamplerState* linear_sampler = nullptr;
  // Face-radiance sampler for the cone march: hardware bilinear XY, point Z (the shader lerps two toroidal slices), wrap
  // XY so interpolation crosses the toroidal seam, clamp Z so a slice-centre sample cannot read a neighbouring cascade.
  ID3D11SamplerState* face_sampler = nullptr;

  // Static capture cache. Keys never include the DSV, its array slice or the shadow group.
  std::unordered_map<uint64_t, uint64_t> captured_epoch = {};
  std::unordered_set<uint64_t> frame_keys = {};
  // M2.6 foliage caster learning. `foliage_draw_pairs` holds the (vertex buffer 0, index buffer) identity of every camera
  // G-buffer draw a foliage pixel shader drew, `solid_draw_pairs` the identity of every other rigid camera G-buffer draw.
  // A shadow draw carries no foliage pixel shader, so its identity is the only thing that can identify a leaf caster. A
  // pair in both sets is ambiguous and keeps casting: losing a building is worse than keeping a leaf.
  std::unordered_set<uint64_t> foliage_draw_pairs = {};
  std::unordered_set<uint64_t> solid_draw_pairs = {};
  uint32_t foliage_ambiguous_pairs = 0u;
  uint32_t frame_foliage_skipped_camera = 0u;
  uint32_t frame_foliage_skipped_shadow = 0u;
  // Foliage exclusion the voxel volume was built with. `valid` is false after a fresh allocation, so the first activation
  // seeds the state instead of reading as a change and wiping the world it was just built with.
  bool world_foliage_exclusion = false;
  bool world_foliage_exclusion_valid = false;
  uint32_t frame_reissues = 0u;
  uint32_t frame_indirect_reissues = 0u;
  uint32_t frame_unculled_indirect = 0u;
  uint32_t frame_unculled_instances = 0u;
  uint32_t static_cache_frame_captures = 0u;
  uint32_t frame_oversized_reissues = 0u;
  uint32_t frame_cache_hits = 0u;
  uint32_t frame_shadow_dedup_hits = 0u;
  uint32_t frame_uncaptured_seen = 0u;
  uint64_t frame_reissue_triangles = 0u;
  // Recapture waves: a step re-queues the current epoch over several frames instead of clearing the cache outright.
  bool recapture_wave_active = false;
  bool recapture_pending = false;
  bool recapture_burst = false;
  // Frame the running wave started. A key that changes every frame keeps the wave uncaptured forever, so the wave expires
  // after kRecaptureWaveMaxFrames instead of waiting for a clean frame that never comes.
  uint64_t recapture_wave_start_frame = 0u;
  float clipmap_camera[3] = {};
  bool clipmap_camera_valid = false;

  // Backend status, published on the same present as tier/debug_view so a failed activation never looks like a silent Off.
  WrvReasonCode backend_reason = WrvReasonCode::NONE;
  std::string backend_status = "off";

  // Persistent world-space lamp cache (render-thread only).
  struct LampEntry {
    WrvCachedLamp lamp = {};
    uint64_t last_seen_ms = 0u;
    // Consecutive polls in which this lamp was entirely inside the camera frustum yet absent from the engine's lit
    // table, i.e. the fixture was disabled, despawned or moved without being re-keyed. Reset by any fresh sample.
    uint8_t frustum_miss_count = 0u;
  };
  std::unordered_map<uint64_t, LampEntry> lamp_map = {};
  std::array<WrvCachedLamp, kWrvLampCapacity> lamp_upload = {};
  uint32_t lamp_upload_count = 0u;
  // Timestamp of the last successful lamp poll: an entry stamped with it is live this poll, everything else is cached.
  uint64_t lamp_last_poll_ms = 0u;
  bool lamp_table_dirty = false;
  bool lamp_copy_pending = false;
  bool lamp_map_pending = false;
  uint64_t lamp_copy_frame = 0u;
  uint32_t lamp_lit_samples = 0u;
  uint32_t lamp_empty_samples = 0u;
  uint32_t lamp_burst_frames = 0u;
  float lamp_camera[3] = {};
  bool lamp_camera_valid = false;
  bool octant_clipmap_reset = false;
  std::array<uint32_t, kMaxWrvCascades> relight_cursor = {};

  // Octant decay: each azimuth sector remembers the clipmap epoch that last credited it, so a stationary camera keeps
  // its mask and a moving one loses coverage after two origin steps.
  std::array<uint64_t, 8> octant_last_epoch = {};
  uint64_t octant_readback_epoch = 0u;

  // Octant readback.
  bool octant_copy_pending = false;
  bool octant_map_pending = false;
  uint32_t octant_frame = 0u;
  uint32_t octant_clipmap = 0u;

  bool t53_bound = false;
  bool t51_bound = false;
  bool t52_bound = false;
  // M2.3: the lighting shader is the only consumer of t51/t53, so the passes run inside its draw. This flag marks the
  // draw that ran them, because the post-draw check must not verify a draw that never bound anything.
  bool lighting_passes_this_draw = false;
  // M2.3 per-frame verdict, cleared whenever a frame or the backend state starts: 0 = the passes did not run this
  // frame, 1 = the views the shader can read match the flags, 2 = they do not.
  uint32_t lighting_bind_state = 0u;
  uint32_t lighting_t51_actual = 0u;
  uint32_t lighting_t51_expected = 0u;
  uint32_t lighting_t53_actual = 0u;
  uint32_t lighting_t53_expected = 0u;
  // M2.8a: Kai's reflective-surface pass (0xDC173E86) runs after the main lighting draw and reads the same t51/t53
  // consumers, but OnLightingDrawn already dropped them. RunLightingPasses records what it bound and the consumer flags
  // it wrote; OnSecondaryLightingDraw replays them for that pass only while the record still belongs to this frame. The
  // views are re-read from state at bind time, never held here, so a chain release cannot leave a dead pointer.
  struct SecondaryLightingBind {
    uint64_t frame = 0u;
    bool valid = false;
    bool t51_gi = false;
    bool t52_spec = false;
    bool t53_debug = false;
    bool t53_ao = false;
    // Which SRV RunAoChain returned: 1 = ao_history[ao_history_index], 2/3 = ao_ping[0]/[1], 4 = ao_output.
    uint32_t ao_source = 0u;
    uint32_t ao_history_index = 0u;
    float debug_bound = 0.f;
    float gi_bound = 0.f;
    float spec_bound = 0.f;
    float ao_bound = 0.f;
    float fill_replace = 0.f;
  };
  SecondaryLightingBind secondary_lighting = {};
  // M2.3 first temporal input that blocked reprojection this frame: 0 = none, 1 = no motion, 2 = guard, 3 = frame 0.
  uint32_t temporal_block = 0u;
  // Guaranteed-covered clipmap half-extent in meters: the GI probe fade finishes inside it, so the clipmap boundary
  // never leaves the fade at 1 where the cone pass has no data.
  float max_reach_m = 0.f;

  // M2.10 profiler per-frame counters, filled while the passes run and read at present.
  uint32_t frame_origin_steps = 0u;
  uint32_t frame_mips_refreshed = 0u;
  std::array<uint32_t, kMaxWrvCascades> frame_relight_slices = {};
  // Delta of the M0 draw counter since the previous present, i.e. the profiler's hooked-draws-observed row.
  uint64_t profiler_last_draws_observed = 0u;

  uint64_t total_reissue_direct = 0u;
  uint64_t total_reissue_indirect = 0u;
  uint64_t total_cache_hits = 0u;
  uint64_t total_shadow_dedup = 0u;

  // M2.4 lamp diagnostic: the last 16 polls' lit and record counts, oldest first once published.
  std::array<uint32_t, 16> lamp_lit_history = {};
  std::array<uint32_t, 16> lamp_record_history = {};
  uint32_t lamp_history_next = 0u;

  // M2.4 spike recorder (render thread). The scopes below accumulate into spike_frame during a frame, and present closes
  // the frame against the present-to-present interval EMA. It stays cheap by timing only the reissue path, the lighting
  // passes and the present work; the whole draw observation is timed only while the debug log is on.
  WrvSpikeFrame spike_frame = {};
  std::array<WrvSpikeFrame, 8> spike_records = {};
  uint32_t spike_record_next = 0u;
  uint32_t spike_record_count = 0u;
  uint64_t spike_intervals = 0u;
  uint64_t spike_count = 0u;
  uint64_t spike_cpu_over_2ms = 0u;
  double spike_average_ms = 0.0;
  double spike_last_present_ms = 0.0;
  double spike_last_interval_ms = 0.0;
  double spike_last_present_us = 0.0;
  bool spike_last_present_valid = false;
  std::array<float, 32> spike_recent = {};
  uint32_t spike_recent_next = 0u;
  uint32_t spike_recent_count = 0u;
  uint32_t spike_tier = 0u;
};

inline WrvBackendState g_backend;
inline WrvGameProfile g_game_profile = WrvGameProfile::Unsupported;

// Injection floats the backend writes per lighting draw. Every pointer belongs to shader_injection and stays valid for
// the lifetime of the add-on.
struct WrvShaderFlagTargets {
  float* enabled = nullptr;
  float* debug_view = nullptr;
  float* debug_bound = nullptr;
  float* gi_bound = nullptr;
  float* ao_bound = nullptr;
  float* ao_mode = nullptr;
  float* gi_intensity = nullptr;
  float* char_gi_strength = nullptr;
  float* char_ambient_replace = nullptr;
  float* char_ao = nullptr;
  float* ao_strength = nullptr;
  float* ao_sky_weight = nullptr;
  float* probe_replace = nullptr;
  float* fill_replace = nullptr;
  float* max_reach = nullptr;
  float* ao_foliage_value = nullptr;
  // M3.1: t52 holds the resolved specular reflection.
  float* spec_bound = nullptr;
  float* refl_intensity = nullptr;
  // M3.4: t52 carries the water trace at a water SSR draw.
  float* water_bound = nullptr;
  // M3.24o: Kai water SSR insert mode (0 Direct, 1 Game Pipeline) for the Kai SSR shaders, reset per frame.
  float* water_insert = nullptr;
};
inline WrvShaderFlagTargets g_flag_targets;

// The add-on's per-frame temporal inputs: the validated RTV4 motion view, the frame index and a guard that clears
// history across loading wipes, resize guards and motion loss. Supplied by addon.cpp, which owns DeviceData.
struct WrvTemporalInputs {
  reshade::api::resource_view motion = {};
  reshade::api::resource_view isfast_noise = {};
  uint64_t frame = 0u;
  bool guard = true;
  // M3.1: Sora 2nd path-traced reflections replace the game cube and the WRV result, so the reflection chain is skipped.
  bool pt_refl_active = false;
};
using WrvTemporalProvider = WrvTemporalInputs (*)(reshade::api::device* device);
inline WrvTemporalProvider g_temporal_provider = nullptr;

inline void SetGameProfile(WrvGameProfile profile) { g_game_profile = profile; }

// M2.10 profiler pass brackets. Defined here because the clipmap clear runs before the pass code below; PassBegin/End
// are thin calls into the profiler's four-frame timestamp ring.
inline void PassBegin(ID3D11DeviceContext* context, profiler::WrvGpuRow row) {
  profiler::Begin(context, row);
}

// Never gated: measuring may have been turned off between the pair, and an open pair must still be closed.
inline void PassEnd(ID3D11DeviceContext* context, profiler::WrvGpuRow row) {
  profiler::End(context, row);
}

// M2.6: the pixel shaders the add-on already classifies as foliage, handed over so the capture path reads the
// authoritative list in addon.cpp instead of a second copy of the hashes.
inline std::unordered_set<uint32_t> g_foliage_pixel_shaders = {};

inline void SetFoliagePixelShaders(const std::unordered_set<uint32_t>& shaders) {
  g_foliage_pixel_shaders = shaders;
}

// M2.4 spike recorder scope: adds one scope's CPU microseconds to `target` when the scope ends. Two steady_clock reads,
// so a scope that would run per observed draw is armed only while the debug log is on; the reissue, lighting and present
// scopes run once per frame or per reissued draw and stay armed.
struct SpikeScope {
  double* target = nullptr;
  std::chrono::steady_clock::time_point begin = {};
  explicit SpikeScope(double* microseconds, bool armed = true) : target(armed ? microseconds : nullptr) {
    if (target != nullptr) begin = std::chrono::steady_clock::now();
  }
  SpikeScope(const SpikeScope&) = delete;
  SpikeScope& operator=(const SpikeScope&) = delete;
  ~SpikeScope() {
    if (target == nullptr) return;
    *target += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
  }
};

// M2.4 spike recorder, called once per present with the clock read at its entry. The interval is present-to-present; the
// first 120 intervals only train the 5 % average, an interval above 1 s is a stall (load, debugger, alt-tab) rather than
// a spike, and every usable interval trains the average, clamped to twice the current average so one hitch cannot
// swallow the next one. The frame's counters are read here because the next frame's draw resets them.
inline void UpdateSpikeRecorder(WrvBackendState& state, std::chrono::steady_clock::time_point present_begin) {
  const auto now = std::chrono::steady_clock::now();
  if (state.tier != state.spike_tier) {
    state.spike_tier = state.tier;
    state.spike_frame = {};
    state.spike_records = {};
    state.spike_record_next = 0u;
    state.spike_record_count = 0u;
    state.spike_intervals = 0u;
    state.spike_count = 0u;
    state.spike_cpu_over_2ms = 0u;
    state.spike_average_ms = 0.0;
    state.spike_last_present_valid = false;
    state.spike_last_interval_ms = 0.0;
    state.spike_recent = {};
    state.spike_recent_next = 0u;
    state.spike_recent_count = 0u;
  }
  const double now_ms = std::chrono::duration<double, std::milli>(now.time_since_epoch()).count();
  WrvSpikeFrame& frame = state.spike_frame;
  frame.frame = state.frame_index;
  frame.present_us = std::max(0.0, std::chrono::duration<double, std::micro>(now - present_begin).count()
                                       - frame.lamp_poll_us);
  state.spike_last_present_us = frame.present_us;
  frame.reissues_direct = state.frame_reissues - state.frame_indirect_reissues;
  frame.reissues_indirect = state.frame_indirect_reissues;
  frame.reissue_triangles = state.frame_reissue_triangles;
  frame.wave_active = state.recapture_wave_active;
  if (!state.spike_last_present_valid) {
    state.spike_last_present_valid = true;
    state.spike_last_present_ms = now_ms;
    state.spike_frame = {};
    return;
  }
  const double interval_ms = now_ms - state.spike_last_present_ms;
  state.spike_last_present_ms = now_ms;
  state.spike_last_interval_ms = interval_ms;
  state.spike_recent[state.spike_recent_next] = static_cast<float>(interval_ms);
  state.spike_recent_next = (state.spike_recent_next + 1u) % static_cast<uint32_t>(state.spike_recent.size());
  if (state.spike_recent_count < state.spike_recent.size()) state.spike_recent_count += 1u;
  const bool usable = interval_ms > 0.0 && interval_ms <= 1000.0;
  const bool spike = usable && state.spike_intervals >= 120u && interval_ms > state.spike_average_ms * 1.3;
  if (usable) {
    state.spike_intervals += 1u;
    const double train_ms = state.spike_average_ms <= 0.0
        ? interval_ms
        : std::min(interval_ms, state.spike_average_ms * 2.0);
    state.spike_average_ms = state.spike_average_ms <= 0.0
        ? interval_ms
        : state.spike_average_ms * 0.95 + train_ms * 0.05;
  }
  if (spike) {
    frame.interval_ms = interval_ms;
    frame.average_ms = state.spike_average_ms;
    // Observation already contains the reissue, and is only timed with the log on; the larger of the two is the WRV CPU
    // cost of the frame against the 2 ms threshold. present_us excludes the lamp poll, which is added back here.
    const double wrv_cpu_us = std::max(frame.observe_us, frame.reissue_us) + frame.lighting_us + frame.present_us
        + frame.lamp_poll_us;
    state.spike_count += 1u;
    if (wrv_cpu_us > 2000.0) state.spike_cpu_over_2ms += 1u;
    state.spike_records[state.spike_record_next] = frame;
    state.spike_record_next = (state.spike_record_next + 1u) % state.spike_records.size();
    if (state.spike_record_count < state.spike_records.size()) state.spike_record_count += 1u;
  }
  state.spike_frame = {};
}

inline void SetShaderFlagTargets(const WrvShaderFlagTargets& targets) { g_flag_targets = targets; }

inline void SetTemporalInputProvider(WrvTemporalProvider provider) { g_temporal_provider = provider; }

inline void WriteFlag(float* target, float value) {
  if (target != nullptr) *target = value;
}

// ReShade D3D11 handles are the native COM pointers, so a view owned by the shared denoise chain can be bound by the
// native context and vice versa (GetImmediateContext relies on the same identity).
inline ID3D11ShaderResourceView* NativeView(reshade::api::resource_view view) {
  return reinterpret_cast<ID3D11ShaderResourceView*>(static_cast<uintptr_t>(view.handle));  // NOLINT(performance-no-int-to-ptr)
}

inline reshade::api::resource_view RxView(ID3D11ShaderResourceView* view) {
  return reshade::api::resource_view{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view))};  // NOLINT(performance-no-int-to-ptr)
}

inline reshade::api::resource_view RxView(ID3D11Buffer* buffer) {
  return reshade::api::resource_view{static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer))};  // NOLINT(performance-no-int-to-ptr)
}

// User intent resolved against backend support. An unsupported executable latches a loud reason instead of reporting Off.
inline uint32_t DesiredTier() {
  const uint32_t requested = EffectiveTier();
  if (g_game_profile == WrvGameProfile::Unsupported) {
    if (requested != 0u) {
      g_backend.backend_reason = WrvReasonCode::BACKEND_UNSUPPORTED_GAME;
      g_backend.backend_status = "unsupported_game";
    }
    return 0u;
  }
  return requested;
}

template <typename T>
inline void ReleaseCom(T*& object) {
  if (object != nullptr) {
    object->Release();
    object = nullptr;
  }
}

// The t51/t53 verdict belongs to one frame and one backend lifetime: either boundary clears it so the report can never
// print the previous frame's result as if the passes had run again.
inline void ClearLightingBindVerdict(WrvBackendState& state) {
  state.lighting_passes_this_draw = false;
  state.lighting_bind_state = 0u;
  state.lighting_t51_actual = 0u;
  state.lighting_t51_expected = 0u;
  state.lighting_t53_actual = 0u;
  state.lighting_t53_expected = 0u;
  state.temporal_block = 0u;
}

// One add-on-owned screen texture with both views. The AO chain creates its seven textures through this pair so a
// release can never leave one of the three handles behind.
inline void ReleaseWrvScreenTexture(WrvBackendState::WrvScreenTexture& slot) {
  ReleaseCom(slot.uav);
  ReleaseCom(slot.srv);
  ReleaseCom(slot.texture);
}

// Releases one per-mip pyramid: every level's SRV and UAV, then the texture.
inline void ReleasePyramid(WrvBackendState::WrvPyramid& pyramid) {
  for (auto*& view : pyramid.uav) ReleaseCom(view);
  for (auto*& view : pyramid.srv) ReleaseCom(view);
  ReleaseCom(pyramid.texture);
}

inline bool CreatePyramid(ID3D11Device* device, uint32_t width, uint32_t height, uint32_t mip_levels,
                          DXGI_FORMAT format, WrvBackendState::WrvPyramid& pyramid) {
  const D3D11_TEXTURE2D_DESC desc = {
      .Width = std::max(1u, width),
      .Height = std::max(1u, height),
      .MipLevels = std::max(1u, mip_levels),
      .ArraySize = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  HRESULT result = device->CreateTexture2D(&desc, nullptr, &pyramid.texture);
  if (FAILED(result)) return false;
  for (uint32_t mip = 0u; mip < desc.MipLevels; ++mip) {
    const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
        .Format = format,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MostDetailedMip = mip, .MipLevels = 1u},
    };
    result = device->CreateShaderResourceView(pyramid.texture, &srv_desc, &pyramid.srv[mip]);
    if (FAILED(result)) break;
    const D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {
        .Format = format,
        .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MipSlice = mip},
    };
    result = device->CreateUnorderedAccessView(pyramid.texture, &uav_desc, &pyramid.uav[mip]);
    if (FAILED(result)) break;
  }
  if (FAILED(result)) {
    ReleasePyramid(pyramid);
    return false;
  }
  return true;
}

inline bool CreateWrvScreenTexture(ID3D11Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                                   WrvBackendState::WrvScreenTexture& slot) {
  const D3D11_TEXTURE2D_DESC desc = {
      .Width = std::max(1u, width),
      .Height = std::max(1u, height),
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  HRESULT result = device->CreateTexture2D(&desc, nullptr, &slot.texture);
  if (SUCCEEDED(result)) result = device->CreateShaderResourceView(slot.texture, nullptr, &slot.srv);
  if (SUCCEEDED(result)) result = device->CreateUnorderedAccessView(slot.texture, nullptr, &slot.uav);
  if (FAILED(result)) {
    ReleaseWrvScreenTexture(slot);
    return false;
  }
  return true;
}

// D3D11 treats a null array pointer with a non-zero count as a no-op, which leaves stale bindings behind. Every unbind in
// this backend passes one of these static null arrays instead.
inline ID3D11UnorderedAccessView* const kNullUavs[8] = {};
inline ID3D11ShaderResourceView* const kNullSrvs[16] = {};
inline ID3D11Buffer* const kNullCbs[14] = {};
inline ID3D11SamplerState* const kNullSamplers[3] = {};

// The compute-stage state a WRV dispatch can disturb: CS shader, b0/b11..b13, t0..t15, u0..u7 and s0..s2. Save it before
// the first dispatch and restore it after the last one, so the game's own compute pass continues untouched and debug_uav
// is unbound before its texture is re-bound as t53.
struct SavedComputeState {
  ID3D11ComputeShader* shader = nullptr;
  std::array<ID3D11Buffer*, 14> constant_buffers = {};
  std::array<ID3D11ShaderResourceView*, 16> shader_resources = {};
  std::array<ID3D11UnorderedAccessView*, 8> unordered_access_views = {};
  // The shared reproject and reflection passes bind s0..s2 and NullComputeSlots nulls s0-s2, so all three are saved.
  std::array<ID3D11SamplerState*, 3> samplers = {};

  void Save(ID3D11DeviceContext* context) {
    context->CSGetShader(&shader, nullptr, nullptr);
    context->CSGetConstantBuffers(0u, static_cast<UINT>(constant_buffers.size()), constant_buffers.data());
    context->CSGetShaderResources(0u, static_cast<UINT>(shader_resources.size()), shader_resources.data());
    context->CSGetUnorderedAccessViews(0u, static_cast<UINT>(unordered_access_views.size()),
                                      unordered_access_views.data());
    context->CSGetSamplers(0u, static_cast<UINT>(samplers.size()), samplers.data());
  }

  void Restore(ID3D11DeviceContext* context) {
    context->CSSetShader(shader, nullptr, 0u);
    context->CSSetConstantBuffers(0u, static_cast<UINT>(constant_buffers.size()), constant_buffers.data());
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(unordered_access_views.size()),
                                       unordered_access_views.data(), nullptr);
    context->CSSetShaderResources(0u, static_cast<UINT>(shader_resources.size()), shader_resources.data());
    context->CSSetSamplers(0u, static_cast<UINT>(samplers.size()), samplers.data());
    if (shader != nullptr) shader->Release();
    for (auto* buffer : constant_buffers) {
      if (buffer != nullptr) buffer->Release();
    }
    for (auto* view : shader_resources) {
      if (view != nullptr) view->Release();
    }
    for (auto* view : unordered_access_views) {
      if (view != nullptr) view->Release();
    }
    for (auto* sampler : samplers) {
      if (sampler != nullptr) sampler->Release();
    }
  }
};

// Latches the failing creation step and its HRESULT so a silent ReleaseAll never looks like the user turning WRV Off.
inline void RecordInitFailure(const char* step, HRESULT result) {
  WrvBackendState& state = g_backend;
  state.backend_reason = WrvReasonCode::BACKEND_INIT_FAILED;
  state.backend_status = std::format("init_failed:{} hr=0x{:08X}", step, static_cast<uint32_t>(result));
  g_log_ring.Push(state.frame_index, "wrv", state.backend_status);
}

inline uint64_t Bytes3D(uint32_t width, uint32_t height, uint32_t depth, uint32_t mip_count, uint32_t bytes_per_voxel) {
  uint64_t total = 0u;
  for (uint32_t mip = 0u; mip < mip_count; ++mip) {
    const uint64_t w = std::max(1u, width >> mip);
    const uint64_t h = std::max(1u, height >> mip);
    const uint64_t d = std::max(1u, depth >> mip);
    total += w * h * d * bytes_per_voxel;
  }
  return total;
}

inline uint32_t CeilDiv(uint32_t value, uint32_t divisor) { return (value + divisor - 1u) / divisor; }

inline int32_t SnapToFour(int32_t value) {
  const int32_t remainder = ((value % 4) + 4) % 4;
  return value - remainder;
}

inline ID3D11Texture3D* CreateTexture3D(ID3D11Device* device, DXGI_FORMAT format, uint32_t width, uint32_t height,
                                       uint32_t depth, uint32_t mip_count, uint32_t bind_flags,
                                       HRESULT* result = nullptr) {
  const D3D11_TEXTURE3D_DESC desc = {
      .Width = width,
      .Height = height,
      .Depth = depth,
      .MipLevels = mip_count,
      .Format = format,
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = bind_flags,
      .CPUAccessFlags = 0u,
      .MiscFlags = 0u,
  };
  ID3D11Texture3D* texture = nullptr;
  const HRESULT create_result = device->CreateTexture3D(&desc, nullptr, &texture);
  if (result != nullptr) *result = create_result;
  if (FAILED(create_result)) return nullptr;
  return texture;
}

inline ID3D11UnorderedAccessView* CreateTexture3DUav(ID3D11Device* device, ID3D11Texture3D* texture,
                                                     DXGI_FORMAT format, uint32_t mip,
                                                     HRESULT* result = nullptr) {
  // A zero-initialized WSize means "no depth" and makes CreateUnorderedAccessView fail for a 3D view.
  const D3D11_UNORDERED_ACCESS_VIEW_DESC desc = {
      .Format = format,
      .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D,
      .Texture3D = {.MipSlice = mip, .FirstWSlice = 0u, .WSize = static_cast<UINT>(-1)},
  };
  ID3D11UnorderedAccessView* view = nullptr;
  const HRESULT create_result = device->CreateUnorderedAccessView(texture, &desc, &view);
  if (result != nullptr) *result = create_result;
  if (FAILED(create_result)) return nullptr;
  return view;
}

inline void ReleaseRawTargets(WrvBackendState& state) {
  ReleaseCom(state.raw_ao_uav);
  ReleaseCom(state.raw_ao_srv);
  ReleaseCom(state.raw_ao_tex);
  state.ao_w = 0u;
  state.ao_h = 0u;
  state.vram_bytes = state.vram_bytes >= state.raw_bytes ? state.vram_bytes - state.raw_bytes : 0u;
  state.raw_bytes = 0u;
}

// Releases the slim AO chain: history, normal history, the a-trous ping-pong pair and the full-resolution output. The
// bytes are tracked separately from vram_bytes so the report can split the raw and AO-chain footprints.
inline void ReleaseAoChain(WrvBackendState& state) {
  for (auto& slot : state.ao_history) ReleaseWrvScreenTexture(slot);
  for (auto& slot : state.ao_normal) ReleaseWrvScreenTexture(slot);
  for (auto& slot : state.ao_ping) ReleaseWrvScreenTexture(slot);
  ReleaseWrvScreenTexture(state.ao_output);
  state.ao_history_index = 0u;
  state.ao_ping_allocated = false;
  state.ao_output_allocated = false;
  state.ao_denoise_bytes = 0u;
  state.ao_history_state = {};
}

// M3.3: the scene-constant copy is ping-ponged and kept for the DNSR temporal pass's hit-distance reprojection, so the
// sky capture and WRV reflections share it. It is released only when neither consumer needs it, not when Sky Lighting
// turns off.
inline void ReleaseSceneCbCopy(WrvBackendState& state) {
  for (auto*& slot : state.sky_scene_cb) ReleaseCom(slot);
  state.sky_scene_cb_index = 0u;
  state.sky_scene_cb_frame.fill(std::numeric_limits<uint64_t>::max());
  state.sky_scene_cb_bytes = 0u;
  state.sky_scene_copied_frame = std::numeric_limits<uint64_t>::max();
}

// M2.8b: releases the remembered sky (two 16x16 RGBA16F captures and the resolve, 2048 bytes each). The Sky Light view's
// openness target follows the view selection and the SH chain release instead.
inline void ReleaseSkyTargets(WrvBackendState& state) {
  const bool had_targets = state.sky_capture[0].texture != nullptr || state.sky_resolved.texture != nullptr;
  for (auto& slot : state.sky_capture) ReleaseWrvScreenTexture(slot);
  ReleaseWrvScreenTexture(state.sky_resolved);
  state.vram_bytes = state.vram_bytes >= state.sky_bytes ? state.vram_bytes - state.sky_bytes : 0u;
  state.sky_bytes = 0u;
  state.sky_index = 0u;
  state.sky_captured_frame = std::numeric_limits<uint64_t>::max();
  if (had_targets) state.sky_reset_count += 1u;
}

// Releases the M2.2 SH chain: the packed depth-normal pyramid, the packed SH pyramid, the fused full-resolution output,
// the M2.6 probe coverage pyramid and the temporal history. The bytes are tracked separately so the report can show the
// SH footprint next to raw/AO.
inline void ReleaseShChain(WrvBackendState& state) {
  ReleaseSkyTargets(state);
  ReleaseWrvScreenTexture(state.sky_open);
  state.vram_bytes = state.vram_bytes >= state.sky_open_bytes ? state.vram_bytes - state.sky_open_bytes : 0u;
  state.sky_open_bytes = 0u;
  ReleasePyramid(state.dn_pyramid);
  for (auto& pyramid : state.sh_pyramid) ReleasePyramid(pyramid);
  ReleasePyramid(state.sh_coverage);
  for (auto& pyramid : state.sh_coverage_history) ReleasePyramid(pyramid);
  for (auto& pair : state.sh_history) {
    for (auto& pyramid : pair) ReleasePyramid(pyramid);
  }
  for (auto& guide : state.sh_history_guide) ReleaseWrvScreenTexture(guide);
  ReleaseWrvScreenTexture(state.sh_gi_out);
  state.sh_w = 0u;
  state.sh_h = 0u;
  state.sh_levels = 0u;
  state.sh_luma_l1 = false;
  state.sh_history_index = 0u;
  state.sh_history_allocated = false;
  state.sh_history_state = {};
  state.vram_bytes = state.vram_bytes >= state.sh_pyramid_bytes ? state.vram_bytes - state.sh_pyramid_bytes : 0u;
  state.sh_pyramid_bytes = 0u;
}

// M2.8b sky capture: edge length of the 16x16 hemispherical-octahedral capture and resolve.
inline constexpr uint32_t kWrvSkySize = 16u;
// The loading-gap threshold matches kDynCubeLoadingStaleFrames in addon.cpp; the backend cannot see that anonymous
// constant.
inline constexpr uint64_t kWrvSkyLoadingStaleFrames = 5u;

// Clears the captures and the resolve: allocation, the feature turning off and a loading gap all go through here so no
// remembered sky survives a scene it was not captured in.
inline void ClearSkyTargets(WrvBackendState& state, ID3D11DeviceContext* context) {
  if (context == nullptr) return;
  const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
  for (auto& slot : state.sky_capture) {
    if (slot.uav != nullptr) context->ClearUnorderedAccessViewFloat(slot.uav, zero);
  }
  if (state.sky_resolved.uav != nullptr) {
    context->ClearUnorderedAccessViewFloat(state.sky_resolved.uav, zero);
  }
  state.sky_index = 0u;
  state.sky_captured_frame = std::numeric_limits<uint64_t>::max();
  state.sky_reset_count += 1u;
}

inline bool EnsureSkyTargets(ID3D11Device* device, ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  if (state.sky_capture[0].texture != nullptr && state.sky_resolved.texture != nullptr) return true;
  ReleaseSkyTargets(state);
  for (auto& slot : state.sky_capture) {
    if (!CreateWrvScreenTexture(device, kWrvSkySize, kWrvSkySize, DXGI_FORMAT_R16G16B16A16_FLOAT, slot)) {
      RecordInitFailure("sky_capture", E_FAIL);
      ReleaseSkyTargets(state);
      return false;
    }
  }
  if (!CreateWrvScreenTexture(device, kWrvSkySize, kWrvSkySize, DXGI_FORMAT_R16G16B16A16_FLOAT, state.sky_resolved)) {
    RecordInitFailure("sky_resolved", E_FAIL);
    ReleaseSkyTargets(state);
    return false;
  }
  ClearSkyTargets(state, context);
  state.sky_bytes = static_cast<uint64_t>(kWrvSkySize) * kWrvSkySize * 8u * 3u;
  state.vram_bytes += state.sky_bytes;
  return true;
}

// M3.21: releases the world-cache table and its footprint accounting.
inline void ReleaseReflectionCache(WrvBackendState& state) {
  ReleaseCom(state.refl_cache_uav);
  ReleaseCom(state.refl_cache_srv);
  ReleaseCom(state.refl_cache_buffer);
  state.vram_bytes = state.vram_bytes >= state.refl_cache_bytes ? state.vram_bytes - state.refl_cache_bytes : 0u;
  state.refl_cache_bytes = 0u;
  state.refl_cache_entries = 0u;
  state.refl_cache_frame = std::numeric_limits<uint64_t>::max();
}

inline void ReleaseGlobalT17ProbeCube(WrvBackendState& state) {
  ReleaseCom(state.probe_global_cube_uav);
  ReleaseCom(state.probe_global_cube_srv);
  ReleaseCom(state.probe_global_cube_tex);
  state.probe_global_cube_res = 0u;
}

// M3.22: releases both reflection probes, their dummy render target and the per-key capture record. The probe shaders and
// its constant buffer are part of the shared pipeline and are released with every other WRV pipeline object.
inline void ReleaseReflectionProbe(WrvBackendState& state) {
  ReleaseGlobalT17ProbeCube(state);
  for (uint32_t probe = 0u; probe < 2u; ++probe) {
    for (uint32_t mip = 0u; mip < kProbeColourMipLevels; ++mip) {
      ReleaseCom(state.probe_colour_mip_uav[probe][mip]);
      ReleaseCom(state.probe_colour_mip_srv[probe][mip]);
    }
    ReleaseCom(state.probe_dsv[probe]);
    ReleaseCom(state.probe_depth_tex[probe]);
    ReleaseCom(state.probe_colour_rtv[probe]);
    ReleaseCom(state.probe_colour_uav[probe]);
    ReleaseCom(state.probe_colour_srv[probe]);
    ReleaseCom(state.probe_colour_tex[probe]);
    ReleaseCom(state.probe_uav[probe]);
    ReleaseCom(state.probe_srv[probe]);
    ReleaseCom(state.probe_tex[probe]);
  }
  for (uint32_t mip = 0u; mip < kProbeColourMipLevels; ++mip) {
    ReleaseCom(state.probe_remote_colour_mip_uav[mip]);
    ReleaseCom(state.probe_remote_colour_mip_srv[mip]);
  }
  ReleaseCom(state.probe_remote_colour_uav);
  ReleaseCom(state.probe_remote_depth_srv);
  state.probe_cb_snapshot = {};
  ReleaseCom(state.probe_dummy_rtv);
  ReleaseCom(state.probe_dummy_tex);
  ReleaseCom(state.probe_floor_uav);
  ReleaseCom(state.probe_floor_staging);
  ReleaseCom(state.probe_floor);
  ReleaseCom(state.probe_remote_accum_uav);
  ReleaseCom(state.probe_remote_accum);
  ReleaseCom(state.probe_calib_accum_srv);
  ReleaseCom(state.probe_calib_accum_uav);
  ReleaseCom(state.probe_calib_accum);
  ReleaseCom(state.probe_remote_staging[0]);
  ReleaseCom(state.probe_remote_staging[1]);
  state.probe_floor_pending = false;
  state.probe_floor_y = 0.f;
  state.probe_floor_valid = false;
  state.probe_floor_surface_count = 0u;
  state.probe_floor_water_count = 0u;
  state.probe_extra_slots = 0u;
  state.extra_probe_centres = {};
  state.extra_probe_valid = {};
  state.extra_probe_frame = {};
  state.probe_fill_is_remote = false;
  state.probe_fill_cache_started = false;
  state.probe_fill_remote_slot = 0u;
  state.probe_remote_pending_centre = {};
  state.probe_remote_pending = false;
  state.probe_remote_anchor_cam = {};
  state.probe_remote_anchor_valid = false;
  state.probe_remote_staging_pending = {};
  state.probe_remote_staging_idx = 0u;
  state.probe_remote_last_dispatch_frame = 0u;
  state.vram_bytes = state.vram_bytes >= state.probe_bytes ? state.vram_bytes - state.probe_bytes : 0u;
  state.probe_bytes = 0u;
  state.probe_resolution = 0u;
  state.probe_colour_mips = 0u;
  state.probe_range = 0.f;
  state.probe_front_valid = false;
  state.probe_fill_active = false;
  state.probe_swap_ready = false;
  state.probe_swap_ready_frame = 0u;
  state.probe_front_mips_dirty = false;
  state.probe_front_needs_calibration = false;
  state.probe_target = 0u;
  state.probe_colour_frame = std::numeric_limits<uint64_t>::max();
  state.probe_captured_generation.clear();
  state.probe_remote_captured_generation.clear();
  state.probe_trace_geom_generation.clear();
  state.probe_trace_remote_geom_generation.clear();
}

// M3.17: releases the per-pixel world-cache debug target and its footprint accounting. Its bytes are kept inside
// refl_bytes, so both are reduced here before the chain subtracts the rest.
inline void ReleaseReflectionCacheDebug(WrvBackendState& state) {
  ReleaseWrvScreenTexture(state.refl_cache_debug);
  state.vram_bytes =
      state.vram_bytes >= state.refl_cache_debug_bytes ? state.vram_bytes - state.refl_cache_debug_bytes : 0u;
  state.refl_bytes =
      state.refl_bytes >= state.refl_cache_debug_bytes ? state.refl_bytes - state.refl_cache_debug_bytes : 0u;
  state.refl_cache_debug_bytes = 0u;
}

// M3.1/M3.2: releases the reflection guide, the trace pair, the full-resolution history and guide ping-pong pairs, the
// screen-space chain and the previous-frame scene colour.
inline void ReleaseReflectionChain(WrvBackendState& state) {
  ReleaseReflectionCache(state);
  ReleaseReflectionCacheDebug(state);
  for (auto& slot : state.refl_history) ReleaseWrvScreenTexture(slot);
  for (auto& slot : state.refl_history_guide) ReleaseWrvScreenTexture(slot);
  ReleaseCom(state.refl_guide_uav);
  ReleaseCom(state.refl_guide_srv);
  ReleaseCom(state.refl_guide_tex);
  ReleaseCom(state.refl_trace_uav);
  ReleaseCom(state.refl_trace_srv);
  ReleaseCom(state.refl_trace_tex);
  ReleaseCom(state.refl_trace_distance_uav);
  ReleaseCom(state.refl_trace_distance_srv);
  ReleaseCom(state.refl_trace_distance_tex);
  state.refl_history_index = 0u;
  state.refl_w = 0u;
  state.refl_h = 0u;
  state.refl_history_state = {};
  state.refl_temporal_active = false;
  state.refl_env_face = 0u;
  state.refl_env_levels = 0u;
  state.vram_bytes = state.vram_bytes >= state.refl_bytes ? state.vram_bytes - state.refl_bytes : 0u;
  state.refl_bytes = 0u;
  // M3.2 screen-space chain: the depth pyramid, the hit pair, the debug source, the ray buffers and the scene history.
  for (auto*& view : state.hiz_mip_srv) ReleaseCom(view);
  ReleaseCom(state.hiz_srv);
  ReleasePyramid(state.hiz);
  ReleaseWrvScreenTexture(state.ssr_result);
  ReleaseWrvScreenTexture(state.ssr_distance);
  ReleaseWrvScreenTexture(state.refl_source);
  ReleaseCom(state.ssr_ray_list_uav);
  ReleaseCom(state.ssr_ray_list_srv);
  ReleaseCom(state.ssr_ray_list);
  ReleaseCom(state.ssr_counter_srv);
  ReleaseCom(state.ssr_counter_uav);
  ReleaseCom(state.ssr_counter);
  ReleaseCom(state.ssr_args_uav);
  ReleaseCom(state.ssr_args);
  ReleaseCom(state.ssr_counter_staging);
  state.ssr_counter_pending = false;
  state.ssr_ray_count = 0u;
  ReleaseCom(state.scene_color_srv);
  ReleaseCom(state.scene_color_tex);
  ReleaseWrvScreenTexture(state.water_refl);
  ReleaseWrvScreenTexture(state.water_source);
  ReleaseCom(state.water_wave_normal_rtv);
  ReleaseWrvScreenTexture(state.water_wave_normal);
  state.water_wave_w = 0u;
  state.water_wave_h = 0u;
  for (auto& slot : state.water_temporal) ReleaseWrvScreenTexture(slot);
  for (auto& slot : state.water_linear_depth) ReleaseWrvScreenTexture(slot);
  state.water_temporal_index = 0u;
  state.water_temporal_state = {};
  state.water_temporal_history_valid = false;
  ReleasePyramid(state.water_fill);
  ReleaseCom(state.water_fill_srv);
  state.water_fill_levels = 0u;
  state.water_w = 0u;
  state.water_h = 0u;
  state.water_refl_active = false;
  state.water_refl_bound = false;
  state.water_hook = "none";
  state.water_reason = "none";
  state.vram_bytes = state.vram_bytes >= state.water_refl_bytes ? state.vram_bytes - state.water_refl_bytes : 0u;
  state.water_refl_bytes = 0u;
  ReleaseCom(state.refl_env_cube_srv);
  state.vram_bytes = state.vram_bytes >= state.scene_color_bytes ? state.vram_bytes - state.scene_color_bytes : 0u;
  state.scene_color_bytes = 0u;
  state.scene_color_format = DXGI_FORMAT_UNKNOWN;
  state.scene_color_w = 0u;
  state.scene_color_h = 0u;
  state.scene_color_mips = 0u;
  state.scene_color_copied_frame = std::numeric_limits<uint64_t>::max();
  state.hiz_levels = 0u;
  state.refl_ssr_active = false;
  // M3.3 denoiser targets and tile/variance masks.
  ReleaseWrvScreenTexture(state.dnsr_spatial);
  // M3.24g hole fill pyramid; its bytes are part of refl_bytes, which the chain subtracted above.
  ReleasePyramid(state.refl_fill);
  ReleaseCom(state.refl_fill_srv);
  state.refl_fill_levels = 0u;
  for (auto& slot : state.dnsr_history) ReleaseWrvScreenTexture(slot);
  for (auto& slot : state.dnsr_guide) ReleaseWrvScreenTexture(slot);
  ReleaseCom(state.dnsr_tile_mask_uav);
  ReleaseCom(state.dnsr_tile_mask_srv);
  ReleaseCom(state.dnsr_tile_mask);
  for (uint32_t slot = 0u; slot < 2u; ++slot) {
    ReleaseCom(state.dnsr_variance_uav[slot]);
    ReleaseCom(state.dnsr_variance_srv[slot]);
    ReleaseCom(state.dnsr_variance[slot]);
  }
  state.dnsr_history_index = 0u;
  state.dnsr_history_state = {};
  state.refl_denoiser_mode = 0u;
  state.dnsr_ready = false;
  state.vram_bytes = state.vram_bytes >= state.refl_ssr_bytes ? state.vram_bytes - state.refl_ssr_bytes : 0u;
  state.refl_ssr_bytes = 0u;
}

// Releases the M2 consumer pair: the raw AO cone target and the slim AO and SH chains.
inline void ReleaseConsumerResources(WrvBackendState& state) {
  ReleaseRawTargets(state);
  ReleaseAoChain(state);
  ReleaseShChain(state);
  ReleaseReflectionChain(state);
}

inline void ReleaseScreenResources(WrvBackendState& state) {
  ReleaseConsumerResources(state);
  ReleaseCom(state.radiance_uav);
  ReleaseCom(state.radiance_srv);
  ReleaseCom(state.radiance_tex);
  ReleaseCom(state.debug_uav);
  ReleaseCom(state.debug_srv);
  ReleaseCom(state.debug_tex);
  state.screen_w = 0u;
  state.screen_h = 0u;
  state.radiance_w = 0u;
  state.radiance_h = 0u;
  state.screen_bytes = 0u;
  state.debug_bytes = 0u;
  state.debug_target_failed = false;
}

inline void ReleaseAll(WrvBackendState& state) {
  for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
    for (auto& uav : state.face_mip_uav[face]) ReleaseCom(uav);
    ReleaseCom(state.face_mip0_srv[face]);
    ReleaseCom(state.face_srv[face]);
    ReleaseCom(state.face_tex[face]);
    ReleaseCom(state.bounce_uav[face]);
    ReleaseCom(state.bounce_srv[face]);
    ReleaseCom(state.bounce_tex[face]);
  }
  ReleaseCom(state.albedo_uav);
  ReleaseCom(state.albedo_srv);
  ReleaseCom(state.albedo_tex);
  ReleaseCom(state.normal_uav);
  ReleaseCom(state.normal_srv);
  ReleaseCom(state.normal_tex);
  ReleaseCom(state.inject_key_uav);
  ReleaseCom(state.inject_key_srv);
  ReleaseCom(state.inject_key_tex);
  ReleaseCom(state.octant_raw_uav);
  for (auto& uav : state.octant_clear_uav) ReleaseCom(uav);
  ReleaseCom(state.octant_srv);
  ReleaseCom(state.octant_buffer);
  ReleaseScreenResources(state);
  ReleaseForwardResources();
  ReleaseCom(state.last_depth_srv);
  ReleaseCom(state.last_mrt0_srv);
  ReleaseCom(state.last_motion_srv);
  ReleaseCom(state.last_env_cube_srv);
  state.last_scene_refl_cb_valid = false;
  ReleaseCom(state.dummy_rtv);
  ReleaseCom(state.dummy_tex);

  ReleaseCom(state.voxelize_shadow_gs);
  ReleaseCom(state.voxelize_camera_gs);
  ReleaseCom(state.voxelize_ps);
  ReleaseCom(state.radiance_cs);
  ReleaseCom(state.clear_cs);
  ReleaseCom(state.inject_cs);
  ReleaseCom(state.inject_key_cs);
  ReleaseCom(state.relight_cs);
  ReleaseCom(state.inject_blend_cs);
  ReleaseCom(state.relight_blend_cs);
  ReleaseCom(state.aniso_cs);
  ReleaseCom(state.debug_cs);
  ReleaseCom(state.diffuse_ao_cs);
  ReleaseCom(state.ao_denoise_cs);
  ReleaseCom(state.ao_filter_cs);
  ReleaseCom(state.ao_upsample_cs);
  ReleaseCom(state.gi_dn_cs);
  ReleaseCom(state.gi_sh_trace_cs);
  ReleaseCom(state.gi_sh_temporal_cs);
  ReleaseCom(state.gi_sh_upsample_cs);
  ReleaseCom(state.gi_sh_eval_cs);
  ReleaseCom(state.sky_capture_cs);
  ReleaseCom(state.sky_resolve_cs);
  ReleaseCom(state.refl_guide_cs);
  ReleaseCom(state.refl_trace_cs);
  ReleaseCom(state.refl_resolve_cs);
  ReleaseCom(state.hiz_cs);
  ReleaseCom(state.ssr_classify_cs);
  ReleaseCom(state.ssr_args_cs);
  ReleaseCom(state.ssr_intersect_cs);
  ReleaseCom(state.dnsr_spatial_cs);
  ReleaseCom(state.dnsr_temporal_cs);
  ReleaseCom(state.dnsr_blur_cs);
  ReleaseCom(state.refl_fill_seed_cs);
  ReleaseCom(state.refl_fill_mips_cs);
  ReleaseCom(state.refl_fill_apply_cs);
  ReleaseCom(state.water_trace_cs);
  ReleaseCom(state.forward_trace_cs);
  ReleaseCom(state.forward_filter_cs);
  ReleaseCom(state.forward_temporal_cs);
  ReleaseForwardResources();
  ReleaseCom(state.water_wave_normal_ps);
  ReleaseCom(state.water_wave_depth_le);
  ReleaseCom(state.water_wave_depth_ge);
  ReleaseCom(state.water_fill_seed_cs);
  ReleaseCom(state.water_fill_apply_cs);
  ReleaseCom(state.water_temporal_cs);
  ReleaseCom(state.refl_cache_write_cs);
  ReleaseCom(state.probe_seed_cs);
  ReleaseCom(state.probe_colour_cs);
  ReleaseCom(state.probe_colour_gather_cs);
  ReleaseCom(state.probe_colour_mips_cs);
  ReleaseCom(state.probe_calibrate_accum_cs);
  ReleaseCom(state.probe_calibrate_apply_cs);
  ReleaseCom(state.probe_to_cube_cs);
  ReleaseCom(state.probe_floor_cs);
  ReleaseCom(state.probe_remote_target_cs);
  ReleaseCom(state.probe_ps);
  ReleaseCom(state.probe_shadow_gs);
  ReleaseCom(state.probe_camera_gs);
  for (auto*& gs : state.probe_camera_uv_gs) ReleaseCom(gs);
  ReleaseCom(state.probe_depth_state);
  ReleaseCom(state.probe_blend_state);
  ReleaseCom(state.reflection_cb);
  ReleaseCom(state.probe_cb);
  ReleaseReflectionProbe(state);
  ReleaseCom(state.static_cache_copy_cs);
  static_cache::Clear();
  for (auto*& buf : state.unculled_indirect_args_ring) ReleaseCom(buf);
  state.unculled_indirect_args_next = 0u;
  instance_cull::Release();
  ReleaseSceneCbCopy(state);
  ReleaseCom(state.voxel_rasterizer);
  ReleaseCom(state.voxel_depth_state);
  ReleaseCom(state.voxel_blend_state);
  ReleaseCom(state.point_sampler);
  ReleaseCom(state.linear_sampler);
  ReleaseCom(state.face_sampler);
  ReleaseCom(state.clipmap_cb);
  ReleaseCom(state.pass_cb);
  ReleaseCom(state.radiance_cb);
  ReleaseCom(state.cone_cb);
  ReleaseCom(state.ao_denoise_cb);
  ReleaseCom(state.sh_cb);
  ReleaseCom(state.gi_sh_temporal_cb);
  ReleaseCom(state.identity_shadow_cb);
  ReleaseCom(state.lamp_srv);
  ReleaseCom(state.lamp_buffer);
  ReleaseCom(state.lamp_staging);
  ReleaseCom(state.lamp_check_lights_staging);
  ReleaseCom(state.lamp_check_tiles_staging);
  ReleaseCom(state.octant_staging);
  state.lamp_staging_bytes = 0u;
  state.lamp_copied_bytes = 0u;
  state.lamp_check_lights_capacity = 0u;
  state.lamp_check_tiles_capacity = 0u;
  state.lamp_check_lights_bytes = 0u;
  state.lamp_check_tiles_bytes = 0u;
  state.lamp_check_pending = false;
  state.lamp_check = {};

  state.captured_epoch.clear();
  state.frame_keys.clear();
  state.foliage_draw_pairs.clear();
  state.solid_draw_pairs.clear();
  state.foliage_ambiguous_pairs = 0u;
  state.frame_foliage_skipped_camera = 0u;
  state.frame_foliage_skipped_shadow = 0u;
  state.world_foliage_exclusion = false;
  state.world_foliage_exclusion_valid = false;
  state.lamp_map.clear();
  state.lamp_upload_count = 0u;
  state.lamp_last_poll_ms = 0u;
  state.lamp_table_dirty = false;
  state.lamp_copy_pending = false;
  state.lamp_map_pending = false;
  state.octant_copy_pending = false;
  state.octant_map_pending = false;
  for (bool& valid : state.origin_valid) valid = false;
  state.vram_bytes = 0u;
  state.tier = 0u;
  state.cascade_count = 0u;
  state.grid[0] = 0u;
  state.grid[1] = 0u;
  state.grid[2] = 0u;
  state.failed_tier = 0u;
  state.t53_bound = false;
  state.t51_bound = false;
  state.t52_bound = false;
  state.refl_bound_frame = false;
  ClearLightingBindVerdict(state);
  state.max_reach_m = 0.f;
  state.gi_temporal_active = false;
  state.ao_temporal_active = false;
  state.refl_temporal_active = false;
  state.frame_reissues = 0u;
  state.frame_indirect_reissues = 0u;
  state.frame_unculled_indirect = 0u;
  state.frame_unculled_instances = 0u;
  state.static_cache_frame_captures = 0u;
  state.frame_oversized_reissues = 0u;
  state.frame_cache_hits = 0u;
  state.frame_shadow_dedup_hits = 0u;
  state.frame_uncaptured_seen = 0u;
  state.frame_reissue_triangles = 0u;
  state.recapture_wave_active = false;
  state.recapture_pending = false;
  state.recapture_burst = false;
  state.recapture_wave_start_frame = 0u;
  state.capture_wave_epoch = state.clipmap_epoch;
  state.clipmap_camera_valid = false;
  state.backend_reason = WrvReasonCode::NONE;
  state.backend_status = "off";
  state.frame_index = 0u;
  state.octant_clipmap_reset = false;
  for (auto& cursor : state.relight_cursor) cursor = 0u;
  state.total_reissue_direct = 0u;
  state.total_reissue_indirect = 0u;
  state.total_cache_hits = 0u;
  state.total_shadow_dedup = 0u;
  state.octant_frame = 0u;
  state.octant_clipmap = 0u;
  state.octant_last_epoch.fill(0u);
  state.octant_readback_epoch = 0u;
  state.aniso_dirty_mask = 0u;
  state.aniso_far_cursor = 1u;
}

inline HRESULT CompileGeometryShader(ID3D11Device* device, const char* entry_point, ID3D11GeometryShader** out) {
  if (renodx::utils::directx::pD3DCompile == nullptr) {
    renodx::utils::directx::Initialize();
  }
  if (renodx::utils::directx::pD3DCompile == nullptr) {
    g_log_ring.Push(g_backend.frame_index, "wrv", "D3DCompile unavailable: d3dcompiler_47.dll could not be loaded");
    return E_FAIL;
  }
  ID3DBlob* code = nullptr;
  ID3DBlob* errors = nullptr;
  const HRESULT result = renodx::utils::directx::pD3DCompile(
      internal::WRV_VOXELIZE_GS_SOURCE, std::strlen(internal::WRV_VOXELIZE_GS_SOURCE), "wrv_voxelize_gs", nullptr,
      nullptr, entry_point, "gs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors);
  if (FAILED(result)) {
    std::string message;
    if (errors != nullptr) {
      message.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
    }
    g_log_ring.Push(g_backend.frame_index, "wrv",
                    std::format("{} compile failed 0x{:08X} {}", entry_point, static_cast<uint32_t>(result), message));
  }
  if (errors != nullptr) errors->Release();
  if (FAILED(result) || code == nullptr) {
    if (code != nullptr) code->Release();
    return FAILED(result) ? result : E_FAIL;
  }
  const HRESULT create_result = device->CreateGeometryShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, out);
  code->Release();
  return create_result;
}

template <typename T, typename CreateFn>
inline HRESULT CreateShaderFromBytes(ID3D11Device* device, std::span<const uint8_t> bytes, T** out, CreateFn create) {
  T* shader = nullptr;
  const HRESULT result = create(device, bytes.data(), bytes.size(), nullptr, &shader);
  if (FAILED(result)) return result;
  *out = shader;
  return S_OK;
}

inline HRESULT CreateComputeShader(ID3D11Device* device, std::span<const uint8_t> bytes, ID3D11ComputeShader** out) {
  return CreateShaderFromBytes(device, bytes, out, [](ID3D11Device* dev, const void* data, size_t size,
                                                     ID3D11ClassLinkage* linkage, ID3D11ComputeShader** shader) {
    return dev->CreateComputeShader(data, size, linkage, shader);
  });
}

inline HRESULT CreatePixelShader(ID3D11Device* device, std::span<const uint8_t> bytes, ID3D11PixelShader** out) {
  return CreateShaderFromBytes(device, bytes, out, [](ID3D11Device* dev, const void* data, size_t size,
                                                     ID3D11ClassLinkage* linkage, ID3D11PixelShader** shader) {
    return dev->CreatePixelShader(data, size, linkage, shader);
  });
}

inline bool EnsureSharedPipeline(ID3D11Device* device) {
  WrvBackendState& state = g_backend;
  if (state.clipmap_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvClipmapCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.clipmap_cb))) return false;
  }
  if (state.pass_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvPassCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.pass_cb))) return false;
  }
  if (state.radiance_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = 16u,
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.radiance_cb))) return false;
  }
  if (state.cone_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvConeCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.cone_cb))) return false;
  }
  if (state.ao_denoise_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvAoDenoiseCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.ao_denoise_cb))) return false;
  }
  if (state.sh_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvShCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.sh_cb))) return false;
  }
  if (state.gi_sh_temporal_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvGiShTemporalCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.gi_sh_temporal_cb))) return false;
  }
  if (state.reflection_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvReflectionCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.reflection_cb))) return false;
  }
  if (state.probe_cb == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(sizeof(WrvProbeCb)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.probe_cb))) return false;
  }
  if (state.identity_shadow_cb == nullptr) {
    const std::array<float, 20> identity = {
        1.f, 0.f, 0.f, 0.f,
        0.f, 1.f, 0.f, 0.f,
        0.f, 0.f, 1.f, 0.f,
        0.f, 0.f, 0.f, 1.f,
        0.f, 0.f, 0.f, 0.f,
    };
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(identity.size() * sizeof(float)),
        .Usage = D3D11_USAGE_IMMUTABLE,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
    };
    const D3D11_SUBRESOURCE_DATA data = {.pSysMem = identity.data()};
    if (FAILED(device->CreateBuffer(&desc, &data, &state.identity_shadow_cb))) return false;
  }
  if (state.lamp_buffer == nullptr) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = static_cast<UINT>(kWrvLampCapacity * sizeof(WrvCachedLamp)),
        .Usage = D3D11_USAGE_DYNAMIC,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE,
        .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,
        .StructureByteStride = static_cast<UINT>(sizeof(WrvCachedLamp)),
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, &state.lamp_buffer))) return false;
    const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
        .Format = DXGI_FORMAT_UNKNOWN,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = kWrvLampCapacity},
    };
    if (FAILED(device->CreateShaderResourceView(state.lamp_buffer, &srv_desc, &state.lamp_srv))) return false;
  }
  if (state.octant_buffer == nullptr) {
    // The R32_TYPELESS UAV below uses D3D11_BUFFER_UAV_FLAG_RAW; without ALLOW_RAW_VIEWS the runtime rejects the view
    // with E_INVALIDARG and the whole backend silently never activates.
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = 8u,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        .CPUAccessFlags = 0u,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
    };
    // A freshly created default buffer holds no defined bits; the report reads both words, so seed them with zero
    // instead of letting an uninitialised mask look like full coverage.
    const uint32_t zero_octants[2] = {0u, 0u};
    const D3D11_SUBRESOURCE_DATA init = {.pSysMem = zero_octants};
    HRESULT result = device->CreateBuffer(&desc, &init, &state.octant_buffer);
    if (FAILED(result)) {
      RecordInitFailure("octant_buffer", result);
      return false;
    }
    const D3D11_UNORDERED_ACCESS_VIEW_DESC raw_desc = {
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = 2u, .Flags = D3D11_BUFFER_UAV_FLAG_RAW},
    };
    result = device->CreateUnorderedAccessView(state.octant_buffer, &raw_desc, &state.octant_raw_uav);
    if (FAILED(result)) {
      RecordInitFailure("octant_raw_uav", result);
      return false;
    }
    for (uint32_t word = 0u; word < 2u; ++word) {
      const D3D11_UNORDERED_ACCESS_VIEW_DESC clear_desc = {
          .Format = DXGI_FORMAT_R32_UINT,
          .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
          .Buffer = {.FirstElement = word, .NumElements = 1u},
      };
      result = device->CreateUnorderedAccessView(state.octant_buffer, &clear_desc, &state.octant_clear_uav[word]);
      if (FAILED(result)) {
        RecordInitFailure("octant_clear_uav", result);
        return false;
      }
    }
    const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
        .Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = 2u},
    };
    result = device->CreateShaderResourceView(state.octant_buffer, &srv_desc, &state.octant_srv);
    if (FAILED(result)) {
      RecordInitFailure("octant_srv", result);
      return false;
    }

    const D3D11_BUFFER_DESC staging_desc = {
        .ByteWidth = 8u,
        .Usage = D3D11_USAGE_STAGING,
        .BindFlags = 0u,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    result = device->CreateBuffer(&staging_desc, nullptr, &state.octant_staging);
    if (FAILED(result)) {
      RecordInitFailure("octant_staging", result);
      return false;
    }
    state.octant_clipmap_reset = true;
  }
  if (state.voxel_rasterizer == nullptr) {
    const D3D11_RASTERIZER_DESC desc = {
        .FillMode = D3D11_FILL_SOLID,
        .CullMode = D3D11_CULL_NONE,
        .FrontCounterClockwise = FALSE,
        .DepthClipEnable = TRUE,
        .ScissorEnable = TRUE,
    };
    const HRESULT result = device->CreateRasterizerState(&desc, &state.voxel_rasterizer);
    if (FAILED(result)) {
      RecordInitFailure("voxel_rasterizer", result);
      return false;
    }
  }
  if (state.voxel_depth_state == nullptr) {
    const D3D11_DEPTH_STENCIL_DESC desc = {
        .DepthEnable = FALSE,
        .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO,
        .DepthFunc = D3D11_COMPARISON_ALWAYS,
        .StencilEnable = FALSE,
    };
    const HRESULT result = device->CreateDepthStencilState(&desc, &state.voxel_depth_state);
    if (FAILED(result)) {
      RecordInitFailure("voxel_depth_state", result);
      return false;
    }
  }
  if (state.voxel_blend_state == nullptr) {
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0].RenderTargetWriteMask = 0u;
    const HRESULT result = device->CreateBlendState(&desc, &state.voxel_blend_state);
    if (FAILED(result)) {
      RecordInitFailure("voxel_blend_state", result);
      return false;
    }
  }
  if (state.point_sampler == nullptr) {
    const D3D11_SAMPLER_DESC desc = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MinLOD = 0.f,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    const HRESULT result = device->CreateSamplerState(&desc, &state.point_sampler);
    if (FAILED(result)) {
      RecordInitFailure("point_sampler", result);
      return false;
    }
  }
  if (state.face_sampler == nullptr) {
    // Bilinear XY with point mip sampling: the shader picks the mip and lerps it itself, and it also lerps the two
    // toroidal Z slices. WRAP XY makes hardware interpolation cross the toroidal seam; CLAMP Z keeps a slice-centre
    // sample from bleeding into the neighbouring cascade's slice.
    const D3D11_SAMPLER_DESC desc = {
        .Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
        .AddressU = D3D11_TEXTURE_ADDRESS_WRAP,
        .AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MinLOD = 0.f,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    const HRESULT result = device->CreateSamplerState(&desc, &state.face_sampler);
    if (FAILED(result)) {
      RecordInitFailure("face_sampler", result);
      return false;
    }
  }
  if (state.linear_sampler == nullptr) {
    // Bilinear clamp: the slim AO reprojector samples the motion vector field with it, the same way the shared chain does.
    const D3D11_SAMPLER_DESC desc = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .MinLOD = 0.f,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };
    const HRESULT result = device->CreateSamplerState(&desc, &state.linear_sampler);
    if (FAILED(result)) {
      RecordInitFailure("linear_sampler", result);
      return false;
    }
  }
  if (state.voxelize_shadow_gs == nullptr) {
    const HRESULT result = CompileGeometryShader(device, "WrvVoxelizeShadowGS", &state.voxelize_shadow_gs);
    if (FAILED(result)) {
      RecordInitFailure("voxelize_shadow_gs", result);
      return false;
    }
  }
  if (state.voxelize_camera_gs == nullptr) {
    const HRESULT result = CompileGeometryShader(device, "WrvVoxelizeCameraGS", &state.voxelize_camera_gs);
    if (FAILED(result)) {
      RecordInitFailure("voxelize_camera_gs", result);
      return false;
    }
  }
  if (state.voxelize_ps == nullptr) {
    const HRESULT result = CreatePixelShader(device, __wrv_voxelize, &state.voxelize_ps);
    if (FAILED(result)) {
      RecordInitFailure("voxelize_ps", result);
      return false;
    }
  }
  // M3.22 reflection probe. A failure here must not disable WRV: the probe only feeds its own debug views, so every step
  // that fails leaves the object null and the lifecycle reports why it is not running.
  if (state.probe_shadow_gs == nullptr) {
    CompileGeometryShader(device, "WrvProbeShadowGS", &state.probe_shadow_gs);
  }
  if (state.probe_camera_gs == nullptr) {
    CompileGeometryShader(device, "WrvProbeCameraGS", &state.probe_camera_gs);
  }
  static constexpr const char* kProbeUvGsNames[6] = {
      "WrvProbeCameraUvReg1GS", "WrvProbeCameraUvReg2GS", "WrvProbeCameraUvReg3GS",
      "WrvProbeCameraUvReg4GS", "WrvProbeCameraUvReg5GS", "WrvProbeCameraUvReg6GS"};
  for (uint32_t i = 0u; i < 6u; ++i) {
    if (state.probe_camera_uv_gs[i] == nullptr) {
      CompileGeometryShader(device, kProbeUvGsNames[i], &state.probe_camera_uv_gs[i]);
    }
  }
  if (state.probe_depth_state == nullptr) {
    const D3D11_DEPTH_STENCIL_DESC desc = {
        .DepthEnable = TRUE,
        .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL,
        .DepthFunc = D3D11_COMPARISON_LESS_EQUAL,
        .StencilEnable = FALSE,
    };
    device->CreateDepthStencilState(&desc, &state.probe_depth_state);
  }
  if (state.probe_blend_state == nullptr) {
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    device->CreateBlendState(&desc, &state.probe_blend_state);
  }
  if (state.probe_ps == nullptr) {
    CreatePixelShader(device, __wrv_probe_capture, &state.probe_ps);
  }
  if (state.probe_seed_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_seed, &state.probe_seed_cs);
  }
  // M3.23b probe colour: optional in the same way, so a failure leaves the colour cubes unused instead of disabling WRV.
  if (state.probe_colour_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_colour, &state.probe_colour_cs);
  }
  if (state.probe_colour_gather_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_colour_gather, &state.probe_colour_gather_cs);
  }
  // M3.24a: the chain rebuild is optional in the same way; a failure leaves the cube's coarser mips empty, so a rough
  // lookup keeps its mip-0 value.
  if (state.probe_colour_mips_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_colour_mips, &state.probe_colour_mips_cs);
  }
#if defined(__wrv_probe_calibrate_accum_EMBED_FILE)
  if (state.probe_calibrate_accum_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_calibrate_accum, &state.probe_calibrate_accum_cs);
  }
#endif
#if defined(__wrv_probe_calibrate_apply_EMBED_FILE)
  if (state.probe_calibrate_apply_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_calibrate_apply, &state.probe_calibrate_apply_cs);
  }
#endif
  if (state.probe_to_cube_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_to_cube, &state.probe_to_cube_cs);
  }
  // M3.24h floor probe: optional in the same way, so a failure leaves the probe at camera height.
  if (state.probe_floor_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_floor, &state.probe_floor_cs);
  }
#if defined(__wrv_probe_remote_target_EMBED_FILE)
  if (state.probe_remote_target_cs == nullptr) {
    CreateComputeShader(device, __wrv_probe_remote_target, &state.probe_remote_target_cs);
  }
#endif
#if defined(__wrv_static_cache_copy_EMBED_FILE)
  if (state.static_cache_copy_cs == nullptr) {
    CreateComputeShader(device, __wrv_static_cache_copy, &state.static_cache_copy_cs);
  }
#endif
  if (state.radiance_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_radiance, &state.radiance_cs);
    if (FAILED(result)) {
      RecordInitFailure("radiance_cs", result);
      return false;
    }
  }
  if (state.clear_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_clear_slab, &state.clear_cs);
    if (FAILED(result)) {
      RecordInitFailure("clear_cs", result);
      return false;
    }
  }
  if (state.inject_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_inject_gbuf, &state.inject_cs);
    if (FAILED(result)) {
      RecordInitFailure("inject_cs", result);
      return false;
    }
  }
  if (state.relight_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_relight, &state.relight_cs);
    if (FAILED(result)) {
      RecordInitFailure("relight_cs", result);
      return false;
    }
  }
  if (state.inject_cs != nullptr && state.inject_key_cs == nullptr) {
    // M3.10: optional. A failure leaves it null and the inject pass runs with the key test disabled, never WRV off.
    CreateComputeShader(device, __wrv_inject_key, &state.inject_key_cs);
  }
  // M3.9/M3.23b: loading an RGBA16F texel through its UAV needs D3D11.1 typed UAV loads for additional formats and the
  // format's own UAV_TYPED_LOAD support. One query serves the voxel blend variants and the probe colour pass; a failure
  // leaves both on their load-free fallback, so WRV never depends on it.
  {
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 options2 = {};
    D3D11_FEATURE_DATA_FORMAT_SUPPORT2 format_support2 = {.InFormat = DXGI_FORMAT_R16G16B16A16_FLOAT};
    state.typed_uav_load =
        SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options2, sizeof(options2)))
        && options2.TypedUAVLoadAdditionalFormats
        && SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &format_support2,
                                                sizeof(format_support2)))
        && (format_support2.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0u;
  }
  if (state.inject_cs != nullptr && state.relight_cs != nullptr && state.typed_uav_load
      && (state.inject_blend_cs == nullptr || state.relight_blend_cs == nullptr)) {
    CreateComputeShader(device, __wrv_inject_gbuf_blend, &state.inject_blend_cs);
    CreateComputeShader(device, __wrv_relight_blend, &state.relight_blend_cs);
  }
  if (state.aniso_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_aniso_mips, &state.aniso_cs);
    if (FAILED(result)) {
      RecordInitFailure("aniso_cs", result);
      return false;
    }
  }
  if (state.debug_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_debug_view, &state.debug_cs);
    if (FAILED(result)) {
      RecordInitFailure("debug_cs", result);
      return false;
    }
  }
  if (state.diffuse_ao_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_diffuse_ao, &state.diffuse_ao_cs);
    if (FAILED(result)) {
      RecordInitFailure("diffuse_ao_cs", result);
      return false;
    }
  }
  if (state.ao_denoise_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_ao_denoise, &state.ao_denoise_cs);
    if (FAILED(result)) {
      RecordInitFailure("ao_denoise_cs", result);
      return false;
    }
  }
  if (state.ao_filter_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_ao_filter, &state.ao_filter_cs);
    if (FAILED(result)) {
      RecordInitFailure("ao_filter_cs", result);
      return false;
    }
  }
  if (state.ao_upsample_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_ao_upsample, &state.ao_upsample_cs);
    if (FAILED(result)) {
      RecordInitFailure("ao_upsample_cs", result);
      return false;
    }
  }
  if (state.gi_dn_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_gi_dn_downsample, &state.gi_dn_cs);
    if (FAILED(result)) {
      RecordInitFailure("gi_dn_cs", result);
      return false;
    }
  }
  if (state.gi_sh_trace_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_gi_sh_trace, &state.gi_sh_trace_cs);
    if (FAILED(result)) {
      RecordInitFailure("gi_sh_trace_cs", result);
      return false;
    }
  }
  if (state.gi_sh_temporal_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_gi_sh_temporal, &state.gi_sh_temporal_cs);
    if (FAILED(result)) {
      RecordInitFailure("gi_sh_temporal_cs", result);
      return false;
    }
  }
  if (state.gi_sh_upsample_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_gi_sh_upsample, &state.gi_sh_upsample_cs);
    if (FAILED(result)) {
      RecordInitFailure("gi_sh_upsample_cs", result);
      return false;
    }
  }
  if (state.gi_sh_eval_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_gi_sh_eval, &state.gi_sh_eval_cs);
    if (FAILED(result)) {
      RecordInitFailure("gi_sh_eval_cs", result);
      return false;
    }
  }
  if (state.sky_capture_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_sky_capture, &state.sky_capture_cs);
    if (FAILED(result)) {
      RecordInitFailure("sky_capture_cs", result);
      return false;
    }
  }
  if (state.sky_resolve_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_sky_resolve, &state.sky_resolve_cs);
    if (FAILED(result)) {
      RecordInitFailure("sky_resolve_cs", result);
      return false;
    }
  }
  if (state.refl_guide_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_refl_guide, &state.refl_guide_cs);
    if (FAILED(result)) {
      RecordInitFailure("refl_guide_cs", result);
      return false;
    }
  }
  if (state.refl_trace_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_refl_trace, &state.refl_trace_cs);
    if (FAILED(result)) {
      RecordInitFailure("refl_trace_cs", result);
      return false;
    }
  }
  if (state.refl_resolve_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_spec_resolve, &state.refl_resolve_cs);
    if (FAILED(result)) {
      RecordInitFailure("refl_resolve_cs", result);
      return false;
    }
  }
  // M3.24g probe thick-hit hole fill. The seed and mip passes are required with the trace; the apply pass loads the trace
  // through its RGBA16F UAV, so it stays optional and a missing capability only leaves the holes on the Miss Fallback.
  if (state.refl_fill_seed_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_refl_fill_seed, &state.refl_fill_seed_cs);
    if (FAILED(result)) {
      RecordInitFailure("refl_fill_seed_cs", result);
      return false;
    }
  }
  if (state.refl_fill_mips_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_refl_fill_mips, &state.refl_fill_mips_cs);
    if (FAILED(result)) {
      RecordInitFailure("refl_fill_mips_cs", result);
      return false;
    }
  }
  if (state.typed_uav_load && state.refl_fill_apply_cs == nullptr) {
    CreateComputeShader(device, __wrv_refl_fill_apply, &state.refl_fill_apply_cs);
  }
  if (state.hiz_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_hiz, &state.hiz_cs);
    if (FAILED(result)) {
      RecordInitFailure("hiz_cs", result);
      return false;
    }
  }
  if (state.ssr_classify_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_sssr_classify, &state.ssr_classify_cs);
    if (FAILED(result)) {
      RecordInitFailure("ssr_classify_cs", result);
      return false;
    }
  }
  if (state.ssr_args_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_sssr_args, &state.ssr_args_cs);
    if (FAILED(result)) {
      RecordInitFailure("ssr_args_cs", result);
      return false;
    }
  }
  if (state.ssr_intersect_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_sssr_intersect, &state.ssr_intersect_cs);
    if (FAILED(result)) {
      RecordInitFailure("ssr_intersect_cs", result);
      return false;
    }
  }
  if (state.dnsr_spatial_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_dnsr_spatial, &state.dnsr_spatial_cs);
    if (FAILED(result)) {
      RecordInitFailure("dnsr_spatial_cs", result);
      return false;
    }
  }
  if (state.dnsr_temporal_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_dnsr_temporal, &state.dnsr_temporal_cs);
    if (FAILED(result)) {
      RecordInitFailure("dnsr_temporal_cs", result);
      return false;
    }
  }
  if (state.dnsr_blur_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_dnsr_blur, &state.dnsr_blur_cs);
    if (FAILED(result)) {
      RecordInitFailure("dnsr_blur_cs", result);
      return false;
    }
  }
  if (state.water_trace_cs == nullptr) {
    const HRESULT result = CreateComputeShader(device, __wrv_water_trace, &state.water_trace_cs);
    if (FAILED(result)) {
      RecordInitFailure("water_trace_cs", result);
      return false;
    }
  }
  if (state.forward_trace_cs == nullptr) {
    CreateComputeShader(device, __wrv_forward_trace, &state.forward_trace_cs);
  }
  if (state.forward_filter_cs == nullptr) {
    CreateComputeShader(device, __wrv_forward_filter, &state.forward_filter_cs);
  }
  if (state.forward_temporal_cs == nullptr) {
    CreateComputeShader(device, __wrv_forward_temporal, &state.forward_temporal_cs);
  }
  // M3.24p Kai water wave normal reissue: optional like the probe shaders, so a failure leaves the wave texture unused.
  if (state.water_wave_normal_ps == nullptr) {
    CreatePixelShader(device, __wrv_water_wave_normal, &state.water_wave_normal_ps);
  }
  if (state.water_wave_depth_le == nullptr) {
    const D3D11_DEPTH_STENCIL_DESC desc = {
        .DepthEnable = TRUE,
        .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO,
        .DepthFunc = D3D11_COMPARISON_LESS_EQUAL,
        .StencilEnable = FALSE,
    };
    device->CreateDepthStencilState(&desc, &state.water_wave_depth_le);
  }
  if (state.water_wave_depth_ge == nullptr) {
    const D3D11_DEPTH_STENCIL_DESC desc = {
        .DepthEnable = TRUE,
        .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO,
        .DepthFunc = D3D11_COMPARISON_GREATER_EQUAL,
        .StencilEnable = FALSE,
    };
    device->CreateDepthStencilState(&desc, &state.water_wave_depth_ge);
  }
  // M3.24h water hole fill: optional like the surface fill, so a failure only leaves water on the Miss Fallback. The
  // apply pass loads the RGBA16F water result through its UAV, so it needs typed UAV loads.
  if (state.water_fill_seed_cs == nullptr) {
    CreateComputeShader(device, __wrv_water_fill_seed, &state.water_fill_seed_cs);
  }
  if (state.typed_uav_load && state.water_fill_apply_cs == nullptr) {
    CreateComputeShader(device, __wrv_water_fill_apply, &state.water_fill_apply_cs);
  }
  // M3.24m water Game Style temporal blend: optional like the hole fill, so a failure only skips the temporal blend.
  if (state.water_temporal_cs == nullptr) {
    CreateComputeShader(device, __wrv_water_temporal, &state.water_temporal_cs);
  }
  // M3.21 world-cache write: optional, so a failure only turns the cache off.
  if (state.refl_cache_write_cs == nullptr) {
    CreateComputeShader(device, __wrv_wcache_write, &state.refl_cache_write_cs);
  }
  return true;
}

inline bool CreateWorldResources(ID3D11Device* device, WrvBackendState& state) {
  const uint32_t width = state.grid[0];
  const uint32_t height = state.grid[1];
  const uint32_t depth = state.grid[2] * state.cascade_count;
  const uint32_t bounce_width = std::max(1u, state.grid[0] / kWrvAnisoMipDivisor);
  const uint32_t bounce_height = std::max(1u, state.grid[1] / kWrvAnisoMipDivisor);
  const uint32_t bounce_depth = std::max(1u, state.grid[2] / kWrvAnisoMipDivisor) * state.cascade_count;

  HRESULT result = S_OK;
  state.albedo_tex = CreateTexture3D(device, DXGI_FORMAT_R32_UINT, width, height, depth, 1u,
                                     D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &result);
  if (state.albedo_tex == nullptr) {
    RecordInitFailure("albedo_tex", result);
    return false;
  }
  state.normal_tex = CreateTexture3D(device, DXGI_FORMAT_R32_UINT, width, height, depth, 1u,
                                     D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &result);
  if (state.normal_tex == nullptr) {
    RecordInitFailure("normal_tex", result);
    return false;
  }
  if (FAILED(device->CreateShaderResourceView(state.albedo_tex, nullptr, &state.albedo_srv))
      || FAILED(device->CreateUnorderedAccessView(state.albedo_tex, nullptr, &state.albedo_uav))
      || FAILED(device->CreateShaderResourceView(state.normal_tex, nullptr, &state.normal_srv))
      || FAILED(device->CreateUnorderedAccessView(state.normal_tex, nullptr, &state.normal_uav))) {
    RecordInitFailure("tier_views", E_FAIL);
    return false;
  }
  state.inject_key_tex = CreateTexture3D(device, DXGI_FORMAT_R32_UINT, width, height, depth, 1u,
                                        D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &result);
  if (state.inject_key_tex != nullptr
      && (FAILED(device->CreateShaderResourceView(state.inject_key_tex, nullptr, &state.inject_key_srv))
          || FAILED(device->CreateUnorderedAccessView(state.inject_key_tex, nullptr, &state.inject_key_uav)))) {
    // M3.10: the key volume is optional; dropping it here keeps the inject pass on its old no-key path.
    ReleaseCom(state.inject_key_uav);
    ReleaseCom(state.inject_key_srv);
    ReleaseCom(state.inject_key_tex);
  }

  for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
    // RGBA16F guarantees typed UAV stores at FL11.0, so the face carries un-premultiplied radiance in .rgb and the
    // surface's directional coverage in .a; the separate R8_UNORM opacity volume is gone.
    state.face_tex[face] = CreateTexture3D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, depth,
                                           kWrvAnisoMipCount,
                                           D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, &result);
    if (state.face_tex[face] == nullptr) {
      RecordInitFailure("face_tex", result);
      return false;
    }
    state.bounce_tex[face] = CreateTexture3D(device, DXGI_FORMAT_R16G16B16A16_FLOAT, bounce_width, bounce_height,
                                             bounce_depth, 1u,
                                             D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, &result);
    if (state.bounce_tex[face] == nullptr) {
      RecordInitFailure("bounce_tex", result);
      return false;
    }
    if (FAILED(device->CreateShaderResourceView(state.face_tex[face], nullptr, &state.face_srv[face]))
        || FAILED(device->CreateShaderResourceView(state.bounce_tex[face], nullptr, &state.bounce_srv[face]))) {
      RecordInitFailure("face_srv", E_FAIL);
      return false;
    }
    state.bounce_uav[face] = CreateTexture3DUav(device, state.bounce_tex[face], DXGI_FORMAT_R16G16B16A16_FLOAT, 0u,
                                                &result);
    if (state.bounce_uav[face] == nullptr) {
      RecordInitFailure("bounce_uav", result);
      return false;
    }
    // Single-mip mip-0 SRV: the fused mip dispatch reads mip 0 while writing mips 1 and 2, and a whole-chain view
    // would overlap those UAV subresources.
    const D3D11_SHADER_RESOURCE_VIEW_DESC mip0_srv_desc = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D,
        .Texture3D = {.MostDetailedMip = 0u, .MipLevels = 1u},
    };
    result = device->CreateShaderResourceView(state.face_tex[face], &mip0_srv_desc, &state.face_mip0_srv[face]);
    if (FAILED(result)) {
      RecordInitFailure("face_mip0_srv", result);
      return false;
    }
    for (uint32_t mip = 0u; mip < kWrvAnisoMipCount; ++mip) {
      state.face_mip_uav[face][mip] = CreateTexture3DUav(device, state.face_tex[face], DXGI_FORMAT_R16G16B16A16_FLOAT,
                                                         mip, &result);
      if (state.face_mip_uav[face][mip] == nullptr) {
        RecordInitFailure("face_mip_uav", result);
        return false;
      }
    }
  }

  state.dummy_tex = nullptr;
  {
    const D3D11_TEXTURE2D_DESC desc = {
        .Width = kWrvDummyRtvSize,
        .Height = kWrvDummyRtvSize,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = DXGI_FORMAT_R8_UNORM,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET,
    };
    result = device->CreateTexture2D(&desc, nullptr, &state.dummy_tex);
    if (FAILED(result)) {
      RecordInitFailure("dummy_tex", result);
      return false;
    }
    result = device->CreateRenderTargetView(state.dummy_tex, nullptr, &state.dummy_rtv);
    if (FAILED(result)) {
      RecordInitFailure("dummy_rtv", result);
      return false;
    }
  }

  // Albedo, normal and the M3.10 inject key are one R32 word per stacked voxel each; the key is skipped when it failed.
  state.vram_bytes = Bytes3D(width, height, depth, 1u, 4u) * 2u
      + (state.inject_key_tex != nullptr ? Bytes3D(width, height, depth, 1u, 4u) : 0u)
      + Bytes3D(width, height, depth, kWrvAnisoMipCount, 8u) * kWrvFaceCount
      + Bytes3D(bounce_width, bounce_height, bounce_depth, 1u, 8u) * kWrvFaceCount
      + kWrvDummyRtvSize * kWrvDummyRtvSize;
  return true;
}

// GPU-clears every world texture a fresh allocation left undefined, so the first frames' radiance and bounce feedback
// read zeros instead of stale memory. The octant words are cleared here too, then the per-frame clear keeps them zero
// unless the voxelizer claims a sector.
inline void ClearWorldResources(ID3D11DeviceContext* context, WrvBackendState& state) {
  const UINT zero_uint[4] = {0u, 0u, 0u, 0u};
  const FLOAT zero_float[4] = {0.f, 0.f, 0.f, 0.f};
  context->ClearUnorderedAccessViewUint(state.albedo_uav, zero_uint);
  context->ClearUnorderedAccessViewUint(state.normal_uav, zero_uint);
  for (ID3D11UnorderedAccessView* uav : state.octant_clear_uav) {
    context->ClearUnorderedAccessViewUint(uav, zero_uint);
  }
  for (const auto& face_uavs : state.face_mip_uav) {
    for (ID3D11UnorderedAccessView* uav : face_uavs) {
      context->ClearUnorderedAccessViewFloat(uav, zero_float);
    }
  }
  for (ID3D11UnorderedAccessView* uav : state.bounce_uav) {
    context->ClearUnorderedAccessViewFloat(uav, zero_float);
  }
  // A fresh allocation has no defined mips, so every cascade must be rebuilt before the amortized refresh takes over.
  state.aniso_dirty_mask = (1u << state.cascade_count) - 1u;
  state.aniso_far_cursor = 1u;
  state.octant_last_epoch.fill(0u);
  state.octant_readback_epoch = 0u;
  state.octant_clipmap = 0u;
  state.octant_clipmap_reset = true;
}

// Radiance is the only always-on screen target. The debug image is allocated on demand by EnsureDebugTarget, so normal
// play with WRV Debug View = Off never pays for an RGBA16F at the internal resolution.
inline bool CreateScreenResources(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t depth_w,
                                  uint32_t depth_h) {
  WrvBackendState& state = g_backend;
  state.vram_bytes = state.vram_bytes >= state.screen_bytes ? state.vram_bytes - state.screen_bytes : 0u;
  state.vram_bytes = state.vram_bytes >= state.debug_bytes ? state.vram_bytes - state.debug_bytes : 0u;
  ReleaseScreenResources(state);
  ReleaseForwardResources();
  if (depth_w == 0u || depth_h == 0u) return false;
  const uint32_t radiance_w = std::max(1u, depth_w / 2u);
  const uint32_t radiance_h = std::max(1u, depth_h / 2u);
  // R11G11B10_FLOAT has no typed-UAV-store support at feature level 11_0, so every mutable WRV target is RGBA16F; the
  // world-space face radiance uses the same format and carries its directional coverage in .a.
  const D3D11_TEXTURE2D_DESC radiance_desc = {
      .Width = radiance_w,
      .Height = radiance_h,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  HRESULT result = device->CreateTexture2D(&radiance_desc, nullptr, &state.radiance_tex);
  if (SUCCEEDED(result)) result = device->CreateShaderResourceView(state.radiance_tex, nullptr, &state.radiance_srv);
  if (SUCCEEDED(result)) result = device->CreateUnorderedAccessView(state.radiance_tex, nullptr, &state.radiance_uav);
  if (FAILED(result)) {
    RecordInitFailure("screen_targets", result);
    ReleaseScreenResources(state);
    return false;
  }
  // The radiance target is written by compute before any pass has covered it, so an undefined allocation would reach
  // the debug view and the injector as garbage on the first frame.
  const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
  context->ClearUnorderedAccessViewFloat(state.radiance_uav, zero);
  state.screen_w = depth_w;
  state.screen_h = depth_h;
  state.radiance_w = radiance_w;
  state.radiance_h = radiance_h;
  state.screen_bytes = static_cast<uint64_t>(radiance_w) * radiance_h * 8u;
  state.vram_bytes += state.screen_bytes;
  return true;
}

// M2.1 raw AO target, created at the AO consumer's own resolution and never from the swapchain. A size change releases
// the AO and SH chains with it, so history never survives a resolution change, a resolution-option switch or the AO
// consumer being toggled off. GI needs no raw target: every GI row runs the SH chain.
inline bool EnsureRawTargets(ID3D11Device* device, ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  if (state.screen_w == 0u || state.screen_h == 0u) return false;
  const uint32_t ao_divisor = WrvAoDivisor();
  const uint32_t ao_w = std::max(1u, ao_divisor == 1u ? state.screen_w : CeilDiv(state.screen_w, ao_divisor));
  const uint32_t ao_h = std::max(1u, ao_divisor == 1u ? state.screen_h : CeilDiv(state.screen_h, ao_divisor));
  if (state.ao_w == ao_w && state.ao_h == ao_h && state.raw_ao_tex != nullptr) {
    return true;
  }
  ReleaseConsumerResources(state);
  const D3D11_TEXTURE2D_DESC desc = {
      .Width = ao_w,
      .Height = ao_h,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16_FLOAT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  HRESULT result = device->CreateTexture2D(&desc, nullptr, &state.raw_ao_tex);
  if (SUCCEEDED(result)) result = device->CreateShaderResourceView(state.raw_ao_tex, nullptr, &state.raw_ao_srv);
  if (SUCCEEDED(result)) result = device->CreateUnorderedAccessView(state.raw_ao_tex, nullptr, &state.raw_ao_uav);
  if (FAILED(result)) {
    RecordInitFailure("raw_ao_target", result);
    ReleaseConsumerResources(state);
    return false;
  }
  const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
  context->ClearUnorderedAccessViewFloat(state.raw_ao_uav, zero);
  state.ao_w = ao_w;
  state.ao_h = ao_h;
  state.raw_bytes = static_cast<uint64_t>(ao_w) * ao_h * 4u;
  state.vram_bytes += state.raw_bytes;
  state.ao_history_state = {};
  state.ao_temporal_active = false;
  return true;
}

// M3.1 reflection chain. The guide and the temporal history live at the internal depth size; the trace colour and its hit
// distance live at the trace divisor. A divisor or size change releases the whole chain so history never survives a
// resolution switch.
inline bool EnsureReflectionChain(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t divisor) {
  WrvBackendState& state = g_backend;
  if (state.screen_w == 0u || state.screen_h == 0u) return false;
  const uint32_t trace_w = std::max(1u, CeilDiv(state.screen_w, std::max(divisor, 1u)));
  const uint32_t trace_h = std::max(1u, CeilDiv(state.screen_h, std::max(divisor, 1u)));
  if (state.refl_guide_tex != nullptr && state.refl_w == trace_w && state.refl_h == trace_h) return true;
  ReleaseReflectionChain(state);
  const auto fail = [&state]() {
    RecordInitFailure("reflection_chain", E_FAIL);
    ReleaseReflectionChain(state);
    return false;
  };
  if (!CreateWrvScreenTexture(device, state.screen_w, state.screen_h, DXGI_FORMAT_R8G8B8A8_UNORM, state.refl_history[0])) {
    return fail();
  }
  // The guide is created as a WrvScreenTexture slot first so the release path stays uniform, then moved into its own
  // members: it is a separate target from the history pair.
  WrvBackendState::WrvScreenTexture guide = {};
  WrvBackendState::WrvScreenTexture trace = {};
  WrvBackendState::WrvScreenTexture trace_distance = {};
  if (!CreateWrvScreenTexture(device, state.screen_w, state.screen_h, DXGI_FORMAT_R8G8B8A8_UNORM, guide)
      || !CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16G16B16A16_FLOAT, trace)
      || !CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16_FLOAT, trace_distance)) {
    ReleaseWrvScreenTexture(guide);
    ReleaseWrvScreenTexture(trace);
    ReleaseWrvScreenTexture(trace_distance);
    return fail();
  }
  state.refl_guide_tex = guide.texture;
  state.refl_guide_srv = guide.srv;
  state.refl_guide_uav = guide.uav;
  state.refl_trace_tex = trace.texture;
  state.refl_trace_srv = trace.srv;
  state.refl_trace_uav = trace.uav;
  state.refl_trace_distance_tex = trace_distance.texture;
  state.refl_trace_distance_srv = trace_distance.srv;
  state.refl_trace_distance_uav = trace_distance.uav;
  for (uint32_t slot = 0u; slot < 2u; ++slot) {
    if (!CreateWrvScreenTexture(device, state.screen_w, state.screen_h, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                state.refl_history[slot])
        || !CreateWrvScreenTexture(device, state.screen_w, state.screen_h, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                   state.refl_history_guide[slot])) {
      return fail();
    }
  }
  const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
  context->ClearUnorderedAccessViewFloat(state.refl_guide_uav, zero);
  context->ClearUnorderedAccessViewFloat(state.refl_trace_uav, zero);
  context->ClearUnorderedAccessViewFloat(state.refl_trace_distance_uav, zero);
  for (auto& slot : state.refl_history) context->ClearUnorderedAccessViewFloat(slot.uav, zero);
  for (auto& slot : state.refl_history_guide) context->ClearUnorderedAccessViewFloat(slot.uav, zero);

  // M3.2 screen-space chain: the hit pair and the debug source at the trace size, the screen-rounded depth pyramid with a
  // whole-chain SRV plus one SRV per level (stage 1 reads level 4), and the typed ray buffers. The pyramid is padded to
  // whole 512-texel blocks per axis so every level halves exactly; the padding holds the reduction identity (far).
  const uint32_t hiz_w = CeilDiv(state.screen_w, 512u) * 512u;
  const uint32_t hiz_h = CeilDiv(state.screen_h, 512u) * 512u;
  const auto create_typed_uav = [device](ID3D11Buffer** buffer, ID3D11UnorderedAccessView** uav, uint32_t count,
                                        bool indirect) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = count * 4u,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        .MiscFlags = indirect ? D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS : 0u,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, buffer))) return false;
    const D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {
        .Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = count},
    };
    return SUCCEEDED(device->CreateUnorderedAccessView(*buffer, &uav_desc, uav));
  };
  constexpr uint32_t kRayCapacity = 1u << 26u;
  const uint64_t rays = static_cast<uint64_t>(trace_w) * trace_h;
  const bool ssr_created =
      CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16G16B16A16_FLOAT, state.ssr_result)
      && CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16_FLOAT, state.ssr_distance)
      && CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16G16B16A16_FLOAT, state.refl_source)
      && rays <= kRayCapacity
      && create_typed_uav(&state.ssr_ray_list, &state.ssr_ray_list_uav, static_cast<uint32_t>(rays), false)
      && create_typed_uav(&state.ssr_counter, &state.ssr_counter_uav, 2u, false)
      && create_typed_uav(&state.ssr_args, &state.ssr_args_uav, 4u, true)
      && CreatePyramid(device, hiz_w, hiz_h, kWrvHizLevels, DXGI_FORMAT_R32_FLOAT, state.hiz);
  if (ssr_created) {
    const D3D11_SHADER_RESOURCE_VIEW_DESC list_srv = {
        .Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = static_cast<UINT>(rays)},
    };
    const D3D11_SHADER_RESOURCE_VIEW_DESC counter_srv = {
        .Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = 2u},
    };
    const D3D11_SHADER_RESOURCE_VIEW_DESC hiz_srv = {
        .Format = DXGI_FORMAT_R32_FLOAT,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MostDetailedMip = 0u, .MipLevels = kWrvHizLevels},
    };
    const D3D11_BUFFER_DESC staging = {
        .ByteWidth = 8u,
        .Usage = D3D11_USAGE_STAGING,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    if (FAILED(device->CreateShaderResourceView(state.ssr_ray_list, &list_srv, &state.ssr_ray_list_srv))
        || FAILED(device->CreateShaderResourceView(state.ssr_counter, &counter_srv, &state.ssr_counter_srv))
        || FAILED(device->CreateShaderResourceView(state.hiz.texture, &hiz_srv, &state.hiz_srv))
        || FAILED(device->CreateBuffer(&staging, nullptr, &state.ssr_counter_staging))) {
      return fail();
    }
    for (uint32_t level = 0u; level < kWrvHizLevels; ++level) {
      const D3D11_SHADER_RESOURCE_VIEW_DESC level_srv = {
          .Format = DXGI_FORMAT_R32_FLOAT,
          .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
          .Texture2D = {.MostDetailedMip = level, .MipLevels = 1u},
      };
      if (FAILED(device->CreateShaderResourceView(state.hiz.texture, &level_srv, &state.hiz_mip_srv[level]))) {
        return fail();
      }
    }
    state.hiz_levels = kWrvHizLevels;
  } else {
    // The screen-space chain is optional: without it the probe trace still runs, so a partial failure must not kill t52.
    for (auto*& view : state.hiz_mip_srv) ReleaseCom(view);
    ReleaseCom(state.hiz_srv);
    ReleasePyramid(state.hiz);
    ReleaseWrvScreenTexture(state.ssr_result);
    ReleaseWrvScreenTexture(state.ssr_distance);
    ReleaseWrvScreenTexture(state.refl_source);
    ReleaseCom(state.ssr_ray_list_uav);
    ReleaseCom(state.ssr_ray_list_srv);
    ReleaseCom(state.ssr_ray_list);
    ReleaseCom(state.ssr_counter_srv);
    ReleaseCom(state.ssr_counter_uav);
    ReleaseCom(state.ssr_counter);
    ReleaseCom(state.ssr_args_uav);
    ReleaseCom(state.ssr_args);
    ReleaseCom(state.ssr_counter_staging);
    state.hiz_levels = 0u;
  }

  // M3.3 denoiser chain. It is optional like the screen-space chain: a failure leaves Simple selected instead of killing
  // t52. Six trace-resolution RGBA16F targets, one tile mask and two temporal variance masks.
  const uint32_t dnsr_tiles_x = CeilDiv(trace_w, 8u);
  const uint32_t dnsr_tiles_y = CeilDiv(trace_h, 8u);
  const uint64_t dnsr_tiles = static_cast<uint64_t>(dnsr_tiles_x) * dnsr_tiles_y;
  const auto create_typed_srv_uav = [device](uint32_t count, ID3D11Buffer** buffer, ID3D11ShaderResourceView** srv,
                                             ID3D11UnorderedAccessView** uav) {
    const D3D11_BUFFER_DESC desc = {
        .ByteWidth = count * 4u,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
    };
    if (FAILED(device->CreateBuffer(&desc, nullptr, buffer))) return false;
    const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
        .Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = count},
    };
    const D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {
        .Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = count},
    };
    return SUCCEEDED(device->CreateShaderResourceView(*buffer, &srv_desc, srv))
        && SUCCEEDED(device->CreateUnorderedAccessView(*buffer, &uav_desc, uav));
  };
  bool dnsr_created =
      dnsr_tiles > 0u && dnsr_tiles * 2u <= 0xFFFFFFFFu
      && CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16G16B16A16_FLOAT, state.dnsr_spatial)
      && create_typed_srv_uav(static_cast<uint32_t>(dnsr_tiles), &state.dnsr_tile_mask, &state.dnsr_tile_mask_srv,
                              &state.dnsr_tile_mask_uav)
      && create_typed_srv_uav(static_cast<uint32_t>(dnsr_tiles * 2u), &state.dnsr_variance[0],
                              &state.dnsr_variance_srv[0], &state.dnsr_variance_uav[0])
      && create_typed_srv_uav(static_cast<uint32_t>(dnsr_tiles * 2u), &state.dnsr_variance[1],
                              &state.dnsr_variance_srv[1], &state.dnsr_variance_uav[1]);
  if (dnsr_created) {
    for (uint32_t slot = 0u; slot < 2u; ++slot) {
      if (!CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16G16B16A16_FLOAT, state.dnsr_history[slot])
          || !CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                     state.dnsr_guide[slot])) {
        dnsr_created = false;
        break;
      }
    }
  }
  uint64_t dnsr_bytes = 0u;
  if (dnsr_created) {
    context->ClearUnorderedAccessViewFloat(state.dnsr_spatial.uav, zero);
    for (auto& slot : state.dnsr_history) context->ClearUnorderedAccessViewFloat(slot.uav, zero);
    for (auto& slot : state.dnsr_guide) context->ClearUnorderedAccessViewFloat(slot.uav, zero);
    const UINT zero_uint[4] = {0u, 0u, 0u, 0u};
    context->ClearUnorderedAccessViewUint(state.dnsr_tile_mask_uav, zero_uint);
    context->ClearUnorderedAccessViewUint(state.dnsr_variance_uav[0], zero_uint);
    context->ClearUnorderedAccessViewUint(state.dnsr_variance_uav[1], zero_uint);
    dnsr_bytes = static_cast<uint64_t>(trace_w) * trace_h * 8u * 5u + dnsr_tiles * 4u + dnsr_tiles * 2u * 4u * 2u;
    state.dnsr_history_index = 0u;
    state.dnsr_history_state = {};
  } else {
    ReleaseWrvScreenTexture(state.dnsr_spatial);
    for (auto& slot : state.dnsr_history) ReleaseWrvScreenTexture(slot);
    for (auto& slot : state.dnsr_guide) ReleaseWrvScreenTexture(slot);
    ReleaseCom(state.dnsr_tile_mask_uav);
    ReleaseCom(state.dnsr_tile_mask_srv);
    ReleaseCom(state.dnsr_tile_mask);
    for (uint32_t slot = 0u; slot < 2u; ++slot) {
      ReleaseCom(state.dnsr_variance_uav[slot]);
      ReleaseCom(state.dnsr_variance_srv[slot]);
      ReleaseCom(state.dnsr_variance[slot]);
    }
  }
  state.dnsr_ready = dnsr_created;

  // M3.24g: the probe thick-hit hole fill's premultiplied coverage pyramid, at the trace size with a full mip chain. The
  // level count stops at the shared pyramid slot count, which still reaches a footprint wider than the screen at every trace
  // size. A failure leaves the pyramid null and the fill simply does not run; reflections keep their other passes.
  const uint32_t fill_levels =
      std::clamp(1u + std::bit_width(std::max(trace_w, trace_h) - 1u), 1u, kWrvPyramidMaxLevels);
  bool fill_created = CreatePyramid(device, trace_w, trace_h, fill_levels, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                    state.refl_fill)
      && SUCCEEDED(device->CreateShaderResourceView(state.refl_fill.texture, nullptr, &state.refl_fill_srv));
  if (!fill_created) {
    ReleasePyramid(state.refl_fill);
    ReleaseCom(state.refl_fill_srv);
  }
  state.refl_fill_levels = fill_created ? fill_levels : 0u;

  state.refl_w = trace_w;
  state.refl_h = trace_h;
  state.refl_history_index = 0u;
  state.refl_history_state = {};
  state.refl_denoiser_mode = 0u;
  state.refl_bytes = static_cast<uint64_t>(state.screen_w) * state.screen_h * 4u
      + static_cast<uint64_t>(trace_w) * trace_h * 8u
      + static_cast<uint64_t>(trace_w) * trace_h * 2u
      + static_cast<uint64_t>(state.screen_w) * state.screen_h * 8u * 4u;
  if (fill_created) {
    // RGBA16F premultiplied pyramid = 4/3 of one trace plane, like the Hi-Z pyramid above.
    state.refl_bytes += static_cast<uint64_t>(trace_w) * trace_h * 8u * 4u / 3u;
  }
  state.vram_bytes += state.refl_bytes;
  state.refl_ssr_bytes = dnsr_bytes;
  if (state.hiz_levels > 0u) {
    // R32_FLOAT pyramid = 4/3 of one padded screen plane; the trace pair is 8 + 2 + 8 bytes per trace texel.
    state.refl_ssr_bytes += static_cast<uint64_t>(hiz_w) * hiz_h * 4u * 4u / 3u
        + static_cast<uint64_t>(trace_w) * trace_h * 18u;
  }
  state.vram_bytes += state.refl_ssr_bytes;
  return true;
}

// M3.21 world-cache entry counts behind World Cache Size 0/1/2: 16, 64 and 128 MB of uint4 entries.
inline constexpr std::array<uint32_t, 3> kWrvReflCacheEntries = {1u << 20u, 1u << 22u, 1u << 23u};

// M3.21: creates the world-cache table at the selected entry count, or rebuilds it when the size changed. A new table is
// cleared, so every zero key starts empty; a failure only turns the cache off and never latches WRV as failed.
inline bool EnsureReflectionCache(ID3D11Device* device, ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  const uint32_t entries = kWrvReflCacheEntries[static_cast<size_t>(
      std::clamp<int>(static_cast<int>(std::lround(g_refl_cache_size)), 0, 2))];
  if (state.refl_cache_buffer != nullptr && state.refl_cache_entries == entries) return true;
  ReleaseReflectionCache(state);
  if (device == nullptr || context == nullptr) return false;

  const D3D11_BUFFER_DESC desc = {
      .ByteWidth = entries * 16u,
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS),
      .CPUAccessFlags = 0u,
      .MiscFlags = static_cast<UINT>(D3D11_RESOURCE_MISC_BUFFER_STRUCTURED),
      .StructureByteStride = 16u,
  };
  bool created = SUCCEEDED(device->CreateBuffer(&desc, nullptr, &state.refl_cache_buffer));
  if (created) {
    created = SUCCEEDED(device->CreateShaderResourceView(state.refl_cache_buffer, nullptr, &state.refl_cache_srv));
  }
  if (created) {
    created = SUCCEEDED(device->CreateUnorderedAccessView(state.refl_cache_buffer, nullptr, &state.refl_cache_uav));
  }
  if (!created) {
    // The world cache is optional: a failed table only turns the cache off, and the write's reason carries this to the
    // report.
    state.refl_cache_reason = "create_failed";
    ReleaseReflectionCache(state);
    return false;
  }
  const UINT empty[4] = {0u, 0u, 0u, 0u};
  context->ClearUnorderedAccessViewUint(state.refl_cache_uav, empty);
  state.refl_cache_entries = entries;
  state.refl_cache_bytes = static_cast<uint64_t>(entries) * 16u;
  state.vram_bytes += state.refl_cache_bytes;
  state.refl_cache_frame = std::numeric_limits<uint64_t>::max();
  return true;
}

inline void ConfigureTier(uint32_t tier, WrvBackendState& state, const WrvCustomEvaluation& custom) {
  if (tier == static_cast<uint32_t>(WrvTier::Custom)) {
    state.cascade_count = custom.cascade_count;
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      state.grid[axis] = custom.grid[axis];
    }
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = custom.voxel_size[cascade];
    }
  } else if (tier == static_cast<uint32_t>(WrvTier::High)) {
    state.cascade_count = 8u;
    state.grid[0] = 128u;
    state.grid[1] = 64u;
    state.grid[2] = 128u;
    const std::array<float, 8> voxel = {0.1875f, 0.375f, 0.75f, 1.50f, 3.00f, 6.00f, 12.00f, 24.00f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = voxel[cascade];
    }
  } else if (tier == static_cast<uint32_t>(WrvTier::Mid)) {
    state.cascade_count = 7u;
    state.grid[0] = 64u;
    state.grid[1] = 32u;
    state.grid[2] = 64u;
    const std::array<float, 7> voxel = {0.28125f, 0.5625f, 1.125f, 2.25f, 4.50f, 9.00f, 18.00f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = cascade < voxel.size() ? voxel[cascade] : voxel.back();
    }
  } else {
    state.cascade_count = 6u;
    state.grid[0] = 64u;
    state.grid[1] = 32u;
    state.grid[2] = 64u;
    const std::array<float, 6> voxel = {0.375f, 0.75f, 1.50f, 3.00f, 6.00f, 12.00f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = cascade < voxel.size() ? voxel[cascade] : voxel.back();
    }
  }
  // Guaranteed-covered half-extent in meters for the GI probe fade. The fade is a distance ramp on the ground plane, so
  // the vertical clipmap extent must not shorten it. The coarsest window is snapped down to a multiple of four voxels, so
  // its +axis face sits at most 4 voxels closer than grid/2; reserving that margin keeps the fade inside real coverage,
  // otherwise it is still 1 where the cone pass writes zeros and leaves a dark ring at the clipmap edge. The lighting
  // shaders keep deltaY / (reach * 0.43), so the host also caps the reach at vertical_reach / 0.43; for the presets
  // (Y = X/2) that is within a fraction of a metre of the old horizontal-only reach, and for a Custom Grid Height it
  // keeps the vertical fade inside the real height. This is not the lamp eviction reach, which uses the box half-diagonal.
  const float grid_x = static_cast<float>(state.grid[0]);
  const float grid_y = static_cast<float>(state.grid[1]);
  const float grid_z = static_cast<float>(state.grid[2]);
  const float far_voxel = state.voxel_size[std::max(1u, state.cascade_count) - 1u];
  const float min_half_grid = 0.5f * std::min(grid_x, grid_z);
  const float horizontal_reach = std::max(1.f, min_half_grid - 4.f) * far_voxel;
  const float vertical_reach = std::max(1.f, 0.5f * grid_y - 4.f) * far_voxel;
  state.max_reach_m = std::min(horizontal_reach, vertical_reach / 0.43f);
}

inline bool EnsureWorldResources(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t tier) {
  WrvBackendState& state = g_backend;
  if (state.failed_tier == tier) return false;
  const bool custom_tier = tier == static_cast<uint32_t>(WrvTier::Custom);
  if (state.tier == tier && state.albedo_tex != nullptr
      && (!custom_tier || state.custom_generation == g_custom_applied_generation)) {
    return true;
  }
  WrvCustomEvaluation custom = {};
  if (custom_tier) {
    custom = EvaluateCustomVolume(g_custom_applied);
    if (!custom.valid) {
      ReleaseAll(state);
      state.failed_tier = tier;
      state.backend_reason = WrvReasonCode::CUSTOM_VOLUME_INVALID;
      state.backend_status = std::format("custom_volume_invalid: {}", custom.reason);
      return false;
    }
  }
  ReleaseAll(state);
  if (tier == 0u) return false;
  state.tier = tier;
  state.backend_reason = WrvReasonCode::NONE;
  state.backend_status = "off";
  ConfigureTier(tier, state, custom);
  state.custom_generation = g_custom_applied_generation;
  bool created = EnsureSharedPipeline(device);
  if (!created) {
    if (state.backend_reason == WrvReasonCode::NONE) RecordInitFailure("pipeline", E_FAIL);
  } else {
    created = CreateWorldResources(device, state);
    if (created) ClearWorldResources(context, state);
  }
  if (!created) {
    // ReleaseAll clears the published status, so keep the failure latched across it.
    const WrvReasonCode reason = state.backend_reason;
    const std::string status = state.backend_status;
    ReleaseAll(state);
    state.failed_tier = tier;
    state.backend_reason = reason;
    state.backend_status = status;
    return false;
  }
  state.backend_reason = WrvReasonCode::NONE;
  state.backend_status = "ok";
  return true;
}

// ---------------------------------------------------------------- clipmap origin / slab clear

// Defined below; the slab clear must publish the new origin into b11 before it dispatches.
inline void UploadClipmapConstants(ID3D11DeviceContext* context);

// Restarts the static capture after the voxel volume was wiped: the next wave re-issues the whole set against a new epoch
// as a burst, so the frames right after a teleport or a foliage-exclusion change refill the clipmap quickly. Shared by the
// teleport branch below and the exclusion change in ObserveWrvDraw so the two restarts cannot drift.
inline void RestartStaticCapture(WrvBackendState& state) {
  state.clipmap_epoch += 1u;
  state.captured_epoch.clear();
  state.foliage_draw_pairs.clear();
  state.solid_draw_pairs.clear();
  state.foliage_ambiguous_pairs = 0u;
  state.recapture_wave_active = true;
  state.recapture_burst = true;
  state.recapture_pending = false;
  state.recapture_wave_start_frame = state.frame_index;
  state.capture_wave_epoch = state.clipmap_epoch;
}

inline void UpdateClipmapOrigins(ID3D11DeviceContext* context, const float camera_pos[3]) {
  WrvBackendState& state = g_backend;
  const SpikeScope clipmap_scope(&state.spike_frame.clipmap_us, profiler::Measuring());
  const bool custom = state.tier == static_cast<uint32_t>(WrvTier::Custom);
  const float teleport_meters = custom ? std::clamp(g_custom_applied.teleport_meters, 4.f, 64.f) : kWrvLampWipeMeters;
  // A jump of the same magnitude that wipes the lamp cache also invalidates every cached static draw at once.
  bool teleport = !state.clipmap_camera_valid;
  if (state.clipmap_camera_valid) {
    const float dx = camera_pos[0] - state.clipmap_camera[0];
    const float dy = camera_pos[1] - state.clipmap_camera[1];
    const float dz = camera_pos[2] - state.clipmap_camera[2];
    teleport = std::sqrt(dx * dx + dy * dy + dz * dz) >= teleport_meters;
  }
  state.clipmap_camera[0] = camera_pos[0];
  state.clipmap_camera[1] = camera_pos[1];
  state.clipmap_camera[2] = camera_pos[2];
  state.clipmap_camera_valid = true;

  bool moved = false;
  int32_t delta[kMaxWrvCascades][3] = {};
  bool cascade_moved[kMaxWrvCascades] = {};
  for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
    const float voxel = state.voxel_size[cascade];
    int32_t raw[3];
    int32_t desired[3];
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      const int32_t center = static_cast<int32_t>(std::floor(camera_pos[axis] / voxel));
      raw[axis] = center - static_cast<int32_t>(state.grid[axis]) / 2;
    }
    if (!state.origin_valid[cascade]) {
      for (uint32_t axis = 0u; axis < 3u; ++axis) {
        desired[axis] = SnapToFour(raw[axis]);
        state.origin[cascade][axis] = desired[axis];
      }
      state.origin_valid[cascade] = true;
      continue;
    }
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      // Hysteresis: hold the current origin while the raw window origin stays inside the -2..N voxel band around it.
      // Plain snapping switches by one snap unit both ways around every boundary, so a camera hovering on one would step
      // the clipmap, and start a capture wave, every frame. Custom raises N from 5; the -2 side stays as it is.
      const int32_t upper = custom
          ? std::clamp(static_cast<int32_t>(std::lround(g_custom_applied.recenter_threshold)), 2, 16)
          : 5;
      const int32_t offset = raw[axis] - state.origin[cascade][axis];
      desired[axis] =
          (offset >= -2 && offset <= upper) ? state.origin[cascade][axis] : SnapToFour(raw[axis]);
      delta[cascade][axis] = desired[axis] - state.origin[cascade][axis];
      if (delta[cascade][axis] != 0) cascade_moved[cascade] = true;
    }
    if (!cascade_moved[cascade]) continue;
    moved = true;
    state.aniso_dirty_mask |= 1u << cascade;
    // Publish the new origin before the clear dispatch. The clear shader resolves WrvStackedFromWindow, i.e.
    // wrap(origin + window), so it must see the origin the clipmap is about to use; clearing against the old origin
    // erases still-visible voxels and leaves the newly exposed band stale.
    for (uint32_t axis = 0u; axis < 3u; ++axis) state.origin[cascade][axis] = desired[axis];
  }
  if (!moved && !teleport) return;
  state.spike_frame.origin_stepped = true;
  state.frame_origin_steps += 1u;

  // Every origin step re-queues the static set for a new epoch. M1 has no CPU-side per-draw world bounds, so it cannot
  // tell which casters touch the newly exposed band; the wave budgets in kSteady*/kBurst* drain the set over several
  // frames instead of clearing the cache outright and stalling one frame. A steady camera re-issues nothing.
  if (teleport) {
    RestartStaticCapture(state);
    // A teleport invalidates every cascade's mips and every sector's coverage at once.
    state.aniso_dirty_mask = (1u << state.cascade_count) - 1u;
    state.octant_last_epoch.fill(0u);
    state.octant_readback_epoch = 0u;
    state.octant_clipmap = 0u;
    state.octant_clipmap_reset = true;
    // Reflection history is view-space, so a teleport must not be blended across it either. The world cache is empty
    // again as well: its cell levels follow the camera distance, and a jump of this size would otherwise leave entries
    // the write pass now addresses at another level.
    state.refl_history_state = {};
    state.dnsr_history_state = {};
    // The probe cubes are anchored to the camera the teleport left behind, so both are dropped and the next frame starts a
    // fresh fill from the new position.
    if (state.probe_tex[0] != nullptr) {
      state.probe_front_valid = false;
      state.probe_fill_active = false;
      state.probe_swap_ready = false;
      state.probe_swap_ready_frame = 0u;
      state.probe_fill_is_remote = false;
      state.probe_fill_cache_started = false;
      state.probe_fill_remote_slot = 0u;
      state.extra_probe_centres = {};
      state.extra_probe_valid = {};
      state.extra_probe_frame = {};
      state.probe_remote_pending = false;
      state.probe_remote_anchor_cam = {};
      state.probe_remote_anchor_valid = false;
      state.probe_captured_generation.clear();
      state.probe_remote_captured_generation.clear();
      state.probe_trace_geom_generation.clear();
      state.probe_trace_remote_geom_generation.clear();
    }
    static_cache::Clear();
    state.probe_floor_pending = false;
    state.probe_floor_y = 0.f;
    state.probe_floor_valid = false;
    state.probe_floor_surface_count = 0u;
    state.probe_floor_water_count = 0u;
    if (state.refl_cache_uav != nullptr) {
      const UINT empty[4] = {0u, 0u, 0u, 0u};
      context->ClearUnorderedAccessViewUint(state.refl_cache_uav, empty);
    }
  } else if (state.recapture_wave_active) {
    state.clipmap_epoch += 1u;
    // The running wave keeps its epoch; this only asks for the next wave.
    state.recapture_pending = true;
  } else {
    state.clipmap_epoch += 1u;
    state.recapture_wave_active = true;
    state.recapture_burst = false;
    state.recapture_pending = false;
    state.recapture_wave_start_frame = state.frame_index;
    state.capture_wave_epoch = state.clipmap_epoch;
  }
  // Keys captured four epochs ago can never be a hit again, so the map is pruned only once it grows past the cap. Keys
  // are stamped with the wave epoch, so the prune measures against that epoch rather than the clipmap step count.
  if (state.captured_epoch.size() > kMaxCapturedEpochEntries) {
    std::erase_if(state.captured_epoch, [epoch = state.capture_wave_epoch](const auto& entry) {
      return entry.second + 4u < epoch;
    });
  }
  if (!moved) return;

  PassBegin(context, profiler::WrvGpuRow::CLIPMAP_CLEAR);
  SavedComputeState saved_compute;
  saved_compute.Save(context);
  UploadClipmapConstants(context);
  ID3D11Buffer* clipmap = state.clipmap_cb;
  context->CSSetConstantBuffers(11u, 1u, &clipmap);

  // Clear only the exposed band on each moved axis with the new origin already in b11. One dispatch clears u0 tier,
  // u1 normal and u2..u7 the six RGBA16F faces: exactly the eight UAV slots FL11.0 allows.
  for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
    if (!cascade_moved[cascade]) continue;
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      if (delta[cascade][axis] == 0) continue;
      const int32_t count = std::min(std::abs(delta[cascade][axis]), static_cast<int32_t>(state.grid[axis]));
      // Origin increasing shifts stored content to lower local indices, so the high band is newly exposed.
      const int32_t minimum = delta[cascade][axis] > 0 ? static_cast<int32_t>(state.grid[axis]) - count : 0;
      WrvPassCb pass = {};
      pass.state[0] = cascade;
      pass.clear_min[axis] = minimum;
      pass.clear_extent[axis] = count;
      for (uint32_t other = 0u; other < 3u; ++other) {
        if (other == axis) continue;
        pass.clear_min[other] = 0;
        pass.clear_extent[other] = static_cast<int32_t>(state.grid[other]);
      }
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      if (FAILED(context->Map(state.pass_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) continue;
      std::memcpy(mapped.pData, &pass, sizeof(pass));
      context->Unmap(state.pass_cb, 0u);

      ID3D11Buffer* constants = state.pass_cb;
      context->CSSetConstantBuffers(12u, 1u, &constants);
      context->CSSetShader(state.clear_cs, nullptr, 0u);
      const UINT groups_x = CeilDiv(static_cast<uint32_t>(pass.clear_extent[0]), 8u);
      const UINT groups_y = CeilDiv(static_cast<uint32_t>(pass.clear_extent[1]), 8u);
      const UINT groups_z = CeilDiv(static_cast<uint32_t>(pass.clear_extent[2]), 4u);
      std::array<ID3D11UnorderedAccessView*, 8> uavs = {
          state.albedo_uav, state.normal_uav, state.face_mip_uav[0][0], state.face_mip_uav[1][0],
          state.face_mip_uav[2][0], state.face_mip_uav[3][0], state.face_mip_uav[4][0], state.face_mip_uav[5][0]};
      context->CSSetUnorderedAccessViews(0u, 8u, uavs.data(), nullptr);
      context->Dispatch(groups_x, groups_y, groups_z);
      context->CSSetUnorderedAccessViews(0u, 8u, kNullUavs, nullptr);
    }
  }
  context->CSSetConstantBuffers(11u, 1u, kNullCbs);
  saved_compute.Restore(context);
  PassEnd(context, profiler::WrvGpuRow::CLIPMAP_CLEAR);
}

inline void UploadClipmapConstants(ID3D11DeviceContext* context) {
  const SpikeScope upload_scope(&g_backend.spike_frame.constant_uploads_us, profiler::Measuring());
  WrvBackendState& state = g_backend;
  WrvClipmapCb cb = {};
  for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      cb.cascade_origin[cascade][axis] = state.origin[cascade][axis];
    }
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      cb.cascade_voxel_size[cascade][axis] = state.voxel_size[cascade];
    }
  }
  cb.grid_dim[0] = state.grid[0];
  cb.grid_dim[1] = state.grid[1];
  cb.grid_dim[2] = state.grid[2];
  cb.grid_dim[3] = state.cascade_count;
  const bool custom = state.tier == static_cast<uint32_t>(WrvTier::Custom);
  cb.cascade_blend_width = custom ? std::clamp(g_custom_applied.blend_width, 1.f, 8.f) : 4.f;
  cb.frame_index = static_cast<uint32_t>(state.frame_index);
  cb.lamp_count = state.lamp_upload_count;
  cb.voxel_octants_mask = state.octant_clipmap;
  const auto& render = internal::g_render;
  cb.camera_pos[0] = render.camera_pos[0];
  cb.camera_pos[1] = render.camera_pos[1];
  cb.camera_pos[2] = render.camera_pos[2];
  cb.camera_pos[3] = g_multi_bounce_gain;
  cb.internal_depth_w = state.screen_w;
  cb.internal_depth_h = state.screen_h;
  cb.sun_shadow[0] = custom ? std::clamp(g_custom_applied.sun_shadow_steps, 1.f, 32.f) : 10.f;
  cb.sun_shadow[1] = custom ? std::clamp(g_custom_applied.sun_shadow_step_voxels, 0.f, 8.f) : 2.f;
  cb.sun_dir[0] = render.sun_dir[0];
  cb.sun_dir[1] = render.sun_dir[1];
  cb.sun_dir[2] = render.sun_dir[2];
  cb.sun_dir[3] = 0.f;
  cb.sun_color[0] = render.sun_color[0];
  cb.sun_color[1] = render.sun_color[1];
  cb.sun_color[2] = render.sun_color[2];
  cb.sun_color[3] = 0.f;
  cb.relight_scale[0] = std::clamp(g_sun_bounce_scale, 0.f, 4.f);
  cb.relight_scale[1] = std::clamp(g_lamp_bounce_scale, 0.f, 4.f);
  cb.relight_scale[2] = std::clamp(g_emissive_bounce_scale, 0.f, 4.f);
  cb.relight_scale[3] = g_shadow_fill >= 0.5f ? std::clamp(g_shadow_fill_strength, 0.f, 2.f) : 0.f;
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(state.clipmap_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(state.clipmap_cb, 0u);
  }
}

inline void UploadPassConstants(ID3D11DeviceContext* context, const WrvPassCb& pass) {
  const SpikeScope upload_scope(&g_backend.spike_frame.constant_uploads_us, profiler::Measuring());
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(g_backend.pass_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    std::memcpy(mapped.pData, &pass, sizeof(pass));
    context->Unmap(g_backend.pass_cb, 0u);
  }
}

// ---------------------------------------------------------------- static voxelizer capture

// The input-assembler buffers of one draw, read once per candidate draw in ObserveWrvDraw so the M2.6 foliage-pair
// learner and the capture key share the same IAGetVertexBuffers/IAGetIndexBuffer results. `index` is zero for a
// non-indexed draw.
struct WrvIaBuffers {
  uint64_t vertex = 0u;
  uint64_t index = 0u;
  uint32_t vertex_stride = 0u;
  uint32_t vertex_offset = 0u;
  uint32_t index_offset = 0u;
};

inline uint64_t ComputeStaticKey(ID3D11DeviceContext* context, const internal::DrawCall& call, const WrvIaBuffers& ia,
                                 uint32_t vs_hash, uint32_t source_tag, bool include_cb1 = true) {
  uint64_t key = 0x517CC1B727220A95ull;
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(source_tag));
  key = falcom_extended_shadows::MixKey64(key, vs_hash);

  if (call.indirect) {
    // DrawInstancedIndirect / DrawIndexedInstancedIndirect: the args buffer and offset are the draw identity. The bound
    // DSV, its array slice and the shadow group are deliberately absent so the same caster deduplicates across slices.
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(call.arguments)));
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(call.arguments_offset));
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(call.indexed ? 1u : 0u));
    key = falcom_extended_shadows::MixKey64(key, ia.vertex);
    key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(ia.vertex_offset) << 32u) | ia.vertex_stride);
    key = falcom_extended_shadows::MixKey64(key, ia.index);
    key = falcom_extended_shadows::MixKey64(key, ia.index_offset);
    return key;
  }

  key = falcom_extended_shadows::MixKey64(key, ia.vertex);
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(ia.vertex_offset) << 32u) | ia.vertex_stride);
  key = falcom_extended_shadows::MixKey64(key, ia.index);
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(ia.index_offset) << 32u)
                                                | static_cast<uint32_t>(call.indexed ? 1u : 0u));
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(call.first) << 32u) | call.count);

  if (include_cb1) {
    key = falcom_extended_shadows::MixKey64(
        key, (static_cast<uint64_t>(call.vertex_offset) << 32u) | call.instance_count);
    key = falcom_extended_shadows::MixKey64(key, call.first_instance);
    // b1 instance constants are part of the draw identity, exactly like ComputeStaticDirectBaseKey.
    ID3D11Buffer* cb1 = nullptr;
    UINT cb1_first = 0u;
    UINT cb1_count = 0u;
    ID3D11DeviceContext1* context1 = nullptr;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
      context1->VSGetConstantBuffers1(1u, 1u, &cb1, &cb1_first, &cb1_count);
      context1->Release();
    } else {
      context->VSGetConstantBuffers(1u, 1u, &cb1);
    }
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cb1)));
    key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(cb1_first) << 32u) | cb1_count);
    if (cb1 != nullptr) cb1->Release();
  }
  return key;
}

inline void ClearFrameOctantMask(ID3D11DeviceContext* context) {
  const UINT zero[4] = {0u, 0u, 0u, 0u};
  context->ClearUnorderedAccessViewUint(g_backend.octant_clear_uav[0], zero);
  if (g_backend.octant_clipmap_reset) {
    context->ClearUnorderedAccessViewUint(g_backend.octant_clear_uav[1], zero);
    g_backend.octant_clipmap_reset = false;
  }
}

// The pipeline a static-draw replay installs around the game's own vertex shader and input assembly. The voxelizer fans a
// triangle out to the clipmap and the reflection probe projects it onto a cube face, so everything that differs between
// them is named here: the geometry and pixel shaders, the UAV list (bound from u1), the dummy render target, the
// rasterizer/depth/blend states, the viewport/scissor extent and the constant buffer bound to both programmable stages.
struct WrvReplayDraw {
  ID3D11GeometryShader* geometry_shader = nullptr;
  ID3D11PixelShader* pixel_shader = nullptr;
  ID3D11RenderTargetView* render_target = nullptr;
  ID3D11DepthStencilView* depth_target = nullptr;
  std::array<ID3D11UnorderedAccessView*, 3> uavs = {};
  uint32_t uav_count = 0u;
  ID3D11RasterizerState* rasterizer = nullptr;
  ID3D11DepthStencilState* depth_state = nullptr;
  ID3D11BlendState* blend_state = nullptr;
  ID3D11Buffer* constants = nullptr;
  uint32_t constants_slot = 0u;
  ID3D11Buffer* ps_clipmap_cb = nullptr;
  bool bind_ps_scene_cb = false;
  ID3D11Buffer* ps_scene_cb = nullptr;
  ID3D11ShaderResourceView* ps_lamp_srv = nullptr;
  bool keep_ps_tex1 = false;
  bool allow_unculled = false;
  uint32_t size = 0u;
};

// Only a direct draw has a CPU-side primitive count; an indirect draw is charged to its own draw cap instead.
inline uint64_t StaticDrawTriangles(ID3D11DeviceContext* context, const internal::DrawCall& call) {
  if (call.indirect) return 0u;
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  context->IAGetPrimitiveTopology(&topology);
  const uint64_t primitives = topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
      ? static_cast<uint64_t>(call.count) / 3u
      : (call.count >= 3u ? static_cast<uint64_t>(call.count) - 2u : 0u);
  return primitives * call.instance_count;
}

struct SavedReplayPipelineState {
  ID3D11DeviceContext* context = nullptr;
  ID3D11DeviceContext1* context1 = nullptr;
  bool saved = false;

  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs = {};
  ID3D11DepthStencilView* dsv = nullptr;
  std::array<ID3D11UnorderedAccessView*, 8> uavs = {};
  UINT rtv_slot_count = 0u;

  std::array<ID3D11Buffer*, 14> gs_cb = {};
  std::array<UINT, 14> gs_first = {};
  std::array<UINT, 14> gs_count = {};
  ID3D11GeometryShader* gs = nullptr;
  ID3D11PixelShader* ps = nullptr;

  bool save_ps_cb0 = false;
  ID3D11Buffer* ps_cb0 = nullptr;
  UINT ps_cb0_first = 0u;
  UINT ps_cb0_count = 0u;

  bool save_ps_cb9 = false;
  ID3D11Buffer* ps_cb9 = nullptr;
  UINT ps_cb9_first = 0u;
  UINT ps_cb9_count = 0u;

  bool save_ps_cb11 = false;
  ID3D11Buffer* ps_cb11 = nullptr;
  UINT ps_cb11_first = 0u;
  UINT ps_cb11_count = 0u;

  int32_t shadow_slot = -1;
  ID3D11Buffer* shadow_cb = nullptr;
  UINT shadow_first = 0u;
  UINT shadow_count = 0u;

  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
  UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors = {};
  UINT scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  ID3D11RasterizerState* rasterizer = nullptr;
  ID3D11DepthStencilState* depth_state = nullptr;
  UINT stencil_reference = 0u;
  ID3D11BlendState* blend_state = nullptr;
  FLOAT blend_factor[4] = {};
  UINT sample_mask = 0u;

  bool save_ps_t3 = false;
  ID3D11ShaderResourceView* ps_t3 = nullptr;
  bool save_ps_t1 = false;
  ID3D11ShaderResourceView* ps_t1 = nullptr;

  SavedReplayPipelineState() = default;
  SavedReplayPipelineState(const SavedReplayPipelineState&) = delete;
  SavedReplayPipelineState& operator=(const SavedReplayPipelineState&) = delete;

  ~SavedReplayPipelineState() { Restore(); }

  void Save(ID3D11DeviceContext* ctx, bool shadow, int32_t in_shadow_slot,
            bool need_ps_cb0, bool need_ps_cb9, bool need_ps_cb11,
            bool need_ps_t3, bool need_ps_t1) {
    if (saved || ctx == nullptr) return;
    context = ctx;
    saved = true;
    save_ps_cb0 = need_ps_cb0;
    save_ps_cb9 = need_ps_cb9;
    save_ps_cb11 = need_ps_cb11;
    save_ps_t3 = need_ps_t3;
    save_ps_t1 = need_ps_t1;
    shadow_slot = (shadow && in_shadow_slot >= 0) ? in_shadow_slot : -1;

    context->OMGetRenderTargetsAndUnorderedAccessViews(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv,
                                                       0u, static_cast<UINT>(uavs.size()), uavs.data());
    rtv_slot_count = 0u;
    for (UINT index = 0u; index < rtvs.size(); ++index) {
      if (rtvs[index] != nullptr) rtv_slot_count = index + 1u;
    }

    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
      context1->GSGetConstantBuffers1(0u, 14u, gs_cb.data(), gs_first.data(), gs_count.data());
      if (save_ps_cb0) {
        context1->PSGetConstantBuffers1(0u, 1u, &ps_cb0, &ps_cb0_first, &ps_cb0_count);
      }
      if (save_ps_cb9) {
        context1->PSGetConstantBuffers1(9u, 1u, &ps_cb9, &ps_cb9_first, &ps_cb9_count);
      }
      if (save_ps_cb11) {
        context1->PSGetConstantBuffers1(11u, 1u, &ps_cb11, &ps_cb11_first, &ps_cb11_count);
      }
    } else {
      context->GSGetConstantBuffers(0u, 14u, gs_cb.data());
      if (save_ps_cb0) {
        context->PSGetConstantBuffers(0u, 1u, &ps_cb0);
      }
      if (save_ps_cb9) {
        context->PSGetConstantBuffers(9u, 1u, &ps_cb9);
      }
      if (save_ps_cb11) {
        context->PSGetConstantBuffers(11u, 1u, &ps_cb11);
      }
    }
    context->GSGetShader(&gs, nullptr, nullptr);
    context->PSGetShader(&ps, nullptr, nullptr);
    if (shadow_slot >= 0) {
      if (context1 != nullptr) {
        context1->VSGetConstantBuffers1(static_cast<UINT>(shadow_slot), 1u, &shadow_cb, &shadow_first,
                                        &shadow_count);
      } else {
        context->VSGetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &shadow_cb);
      }
    }
    viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context->RSGetViewports(&viewport_count, viewports.data());
    scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context->RSGetScissorRects(&scissor_count, scissors.data());
    context->RSGetState(&rasterizer);
    context->OMGetDepthStencilState(&depth_state, &stencil_reference);
    context->OMGetBlendState(&blend_state, blend_factor, &sample_mask);
    if (save_ps_t3) {
      context->PSGetShaderResources(3u, 1u, &ps_t3);
    }
    if (save_ps_t1) {
      context->PSGetShaderResources(1u, 1u, &ps_t1);
    }
  }

  void Restore() {
    if (!saved || context == nullptr) return;
    saved = false;

    context->OMSetDepthStencilState(depth_state, stencil_reference);
    context->OMSetBlendState(blend_state, blend_factor, sample_mask);
    context->RSSetState(rasterizer);
    context->RSSetScissorRects(scissor_count, scissors.data());
    context->RSSetViewports(viewport_count, viewports.data());
    // D3D11 requires OM UAV slots to start at or above the RTV count, so the saved views are restored at that offset.
    const UINT saved_uav_slot = rtv_slot_count;
    const UINT saved_uav_count = static_cast<UINT>(uavs.size()) - saved_uav_slot;
    if (saved_uav_count == 0u) {
      context->OMSetRenderTargets(rtv_slot_count, rtvs.data(), dsv);
    } else {
      context->OMSetRenderTargetsAndUnorderedAccessViews(rtv_slot_count, rtvs.data(), dsv,
                                                         saved_uav_slot, saved_uav_count,
                                                         uavs.data() + saved_uav_slot, nullptr);
    }
    context->PSSetShader(ps, nullptr, 0u);
    context->GSSetShader(gs, nullptr, 0u);
    if (context1 != nullptr) {
      context1->GSSetConstantBuffers1(0u, 14u, gs_cb.data(), gs_first.data(), gs_count.data());
      const auto restore_ps_cb = [&](UINT slot, ID3D11Buffer* buf, UINT first, UINT count) {
        if (buf == nullptr || (first == 0u && count == 4096u)) {
          context->PSSetConstantBuffers(slot, 1u, &buf);
        } else {
          context1->PSSetConstantBuffers1(slot, 1u, &buf, &first, &count);
        }
      };
      if (save_ps_cb0) restore_ps_cb(0u, ps_cb0, ps_cb0_first, ps_cb0_count);
      if (save_ps_cb9) restore_ps_cb(9u, ps_cb9, ps_cb9_first, ps_cb9_count);
      if (save_ps_cb11) restore_ps_cb(11u, ps_cb11, ps_cb11_first, ps_cb11_count);
      if (shadow_slot >= 0) {
        if (shadow_cb == nullptr || (shadow_first == 0u && shadow_count == 4096u)) {
          context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &shadow_cb);
        } else {
          context1->VSSetConstantBuffers1(static_cast<UINT>(shadow_slot), 1u, &shadow_cb, &shadow_first,
                                          &shadow_count);
        }
      }
      context1->Release();
      context1 = nullptr;
    } else {
      context->GSSetConstantBuffers(0u, 14u, gs_cb.data());
      if (save_ps_cb0) context->PSSetConstantBuffers(0u, 1u, &ps_cb0);
      if (save_ps_cb9) context->PSSetConstantBuffers(9u, 1u, &ps_cb9);
      if (save_ps_cb11) context->PSSetConstantBuffers(11u, 1u, &ps_cb11);
      if (shadow_slot >= 0) {
        context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &shadow_cb);
      }
    }
    if (save_ps_t1) {
      context->PSSetShaderResources(1u, 1u, &ps_t1);
      if (ps_t1 != nullptr) {
        ps_t1->Release();
        ps_t1 = nullptr;
      }
    }
    if (save_ps_t3) {
      context->PSSetShaderResources(3u, 1u, &ps_t3);
      if (ps_t3 != nullptr) {
        ps_t3->Release();
        ps_t3 = nullptr;
      }
    }
    if (shadow_cb != nullptr) { shadow_cb->Release(); shadow_cb = nullptr; }
    if (ps_cb0 != nullptr) { ps_cb0->Release(); ps_cb0 = nullptr; }
    if (ps_cb9 != nullptr) { ps_cb9->Release(); ps_cb9 = nullptr; }
    if (ps_cb11 != nullptr) { ps_cb11->Release(); ps_cb11 = nullptr; }
    for (auto*& buffer : gs_cb) {
      if (buffer != nullptr) { buffer->Release(); buffer = nullptr; }
    }
    if (ps != nullptr) { ps->Release(); ps = nullptr; }
    if (gs != nullptr) { gs->Release(); gs = nullptr; }
    if (rasterizer != nullptr) { rasterizer->Release(); rasterizer = nullptr; }
    if (depth_state != nullptr) { depth_state->Release(); depth_state = nullptr; }
    if (blend_state != nullptr) { blend_state->Release(); blend_state = nullptr; }
    for (auto*& uav : uavs) {
      if (uav != nullptr) { uav->Release(); uav = nullptr; }
    }
    for (auto*& rtv : rtvs) {
      if (rtv != nullptr) { rtv->Release(); rtv = nullptr; }
    }
    if (dsv != nullptr) { dsv->Release(); dsv = nullptr; }
    context = nullptr;
  }
};

inline void IssueReplayDrawWithState(ID3D11DeviceContext* context, const internal::DrawCall& call, bool shadow,
                                     int32_t shadow_cb_slot, ID3D11Buffer* scene_cb, const WrvReplayDraw& draw,
                                     const SavedReplayPipelineState& saved_state) {
  WrvBackendState& state = g_backend;
  const int32_t shadow_slot = shadow ? shadow_cb_slot : -1;

  const D3D11_VIEWPORT voxel_viewport = {
      .TopLeftX = 0.f,
      .TopLeftY = 0.f,
      .Width = static_cast<float>(draw.size),
      .Height = static_cast<float>(draw.size),
      .MinDepth = 0.f,
      .MaxDepth = 1.f,
  };
  const D3D11_RECT voxel_scissor = {.left = 0,
                                    .top = 0,
                                    .right = static_cast<LONG>(draw.size),
                                    .bottom = static_cast<LONG>(draw.size)};
  context->GSSetShader(draw.geometry_shader, nullptr, 0u);
  context->PSSetShader(draw.pixel_shader, nullptr, 0u);
  if (draw.constants != nullptr) {
    context->GSSetConstantBuffers(draw.constants_slot, 1u, &draw.constants);
    context->PSSetConstantBuffers(draw.constants_slot, 1u, &draw.constants);
  }
  if (draw.ps_clipmap_cb != nullptr) {
    context->PSSetConstantBuffers(11u, 1u, &draw.ps_clipmap_cb);
  }
  if (draw.bind_ps_scene_cb) {
    context->PSSetConstantBuffers(0u, 1u, &draw.ps_scene_cb);
  }
  if (draw.ps_lamp_srv != nullptr) {
    context->PSSetShaderResources(3u, 1u, &draw.ps_lamp_srv);
  }
  if (draw.pixel_shader == state.probe_ps) {
    bool clear_ps_tex1 = false;
    if (!draw.keep_ps_tex1) {
      clear_ps_tex1 = true;
    } else if (saved_state.ps_t1 != nullptr) {
      D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
      saved_state.ps_t1->GetDesc(&view_desc);
      if (view_desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D
          || !static_cache::IsColourOverlayFormat(view_desc.Format)) {
        clear_ps_tex1 = true;
      }
    }
    if (clear_ps_tex1) {
      ID3D11ShaderResourceView* const null_srv = nullptr;
      context->PSSetShaderResources(1u, 1u, &null_srv);
    }
  }
  if (!shadow && scene_cb != nullptr) {
    context->GSSetConstantBuffers(2u, 1u, &scene_cb);
  }
  if (shadow && shadow_slot >= 0) {
    context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &state.identity_shadow_cb);
  }
  // The draw's UAVs are declared at u1.., so the start slot follows the single render target.
  context->OMSetRenderTargetsAndUnorderedAccessViews(1u, &draw.render_target, draw.depth_target, 1u, draw.uav_count,
                                                     draw.uavs.data(), nullptr);
  context->RSSetViewports(1u, &voxel_viewport);
  context->RSSetScissorRects(1u, &voxel_scissor);
  context->RSSetState(draw.rasterizer);
  context->OMSetDepthStencilState(draw.depth_state, 0u);
  context->OMSetBlendState(draw.blend_state, nullptr, 0xFFFFFFFFu);

  if (call.indirect) {
    ID3D11ShaderResourceView* unculled_srv = nullptr;
    uint32_t unculled_instances = 0u;
    const bool use_unculled = draw.allow_unculled && g_wrv_unculled_instance_capture >= 0.5f
        && call.arguments != nullptr && falcom_capture::CanUseUnculledIndirect()
        && instance_cull::TryResolveUnculledForDraw(call.arguments, &unculled_srv, &unculled_instances);
    if (use_unculled) {
      const uint32_t draw_instances = falcom_capture::TryConsumeUnculledInstances(unculled_instances);
      ID3D11Buffer* slot_buf = nullptr;
      if (draw_instances > 0u) {
        ID3D11Buffer*& ring_slot = state.unculled_indirect_args_ring[state.unculled_indirect_args_next++ & 31u];
        if (ring_slot == nullptr) {
          ID3D11Device* device = nullptr;
          context->GetDevice(&device);
          if (device != nullptr) {
            const D3D11_BUFFER_DESC args_desc = {
                .ByteWidth = 20u,
                .Usage = D3D11_USAGE_DEFAULT,
                .BindFlags = 0u,
                .CPUAccessFlags = 0u,
                .MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,
                .StructureByteStride = 0u,
            };
            device->CreateBuffer(&args_desc, nullptr, &ring_slot);
            device->Release();
          }
        }
        slot_buf = ring_slot;
      }
      if (draw_instances > 0u && slot_buf != nullptr) {
        const D3D11_BOX src_box = {
            .left = call.arguments_offset,
            .top = 0u,
            .front = 0u,
            .right = call.arguments_offset + (call.indexed ? 20u : 16u),
            .bottom = 1u,
            .back = 1u,
        };
        context->CopySubresourceRegion(slot_buf, 0u, 0u, 0u, 0u, call.arguments, 0u, &src_box);
        state.frame_unculled_indirect += 1u;
        state.frame_unculled_instances += draw_instances;
        const D3D11_BOX inst_box = {
            .left = 4u,
            .top = 0u,
            .front = 0u,
            .right = 8u,
            .bottom = 1u,
            .back = 1u,
        };
        context->UpdateSubresource(slot_buf, 0u, &inst_box, &draw_instances, 0u, 0u);
        // Falcom VS declares instances_g at t15.
        ID3D11ShaderResourceView* saved_vs_srv = nullptr;
        context->VSGetShaderResources(15u, 1u, &saved_vs_srv);
        context->VSSetShaderResources(15u, 1u, &unculled_srv);
        if (call.indexed) {
          context->DrawIndexedInstancedIndirect(slot_buf, 0u);
        } else {
          context->DrawInstancedIndirect(slot_buf, 0u);
        }
        context->VSSetShaderResources(15u, 1u, &saved_vs_srv);
        if (saved_vs_srv != nullptr) saved_vs_srv->Release();
      } else if (call.indexed) {
        context->DrawIndexedInstancedIndirect(call.arguments, call.arguments_offset);
      } else {
        context->DrawInstancedIndirect(call.arguments, call.arguments_offset);
      }
      unculled_srv->Release();
    } else if (call.indexed) {
      context->DrawIndexedInstancedIndirect(call.arguments, call.arguments_offset);
    } else {
      context->DrawInstancedIndirect(call.arguments, call.arguments_offset);
    }
  } else if (call.indexed) {
    context->DrawIndexedInstanced(call.count, call.instance_count, call.first, call.vertex_offset, call.first_instance);
  } else {
    context->DrawInstanced(call.count, call.instance_count, call.first, call.first_instance);
  }
}

inline void ReplayStaticDraw(ID3D11DeviceContext* context, const internal::DrawCall& call, bool shadow,
                             int32_t shadow_cb_slot, ID3D11Buffer* scene_cb, const WrvReplayDraw& draw) {
  WrvBackendState& state = g_backend;
  SavedReplayPipelineState saved_state;
  saved_state.Save(context, shadow, shadow_cb_slot,
                   draw.bind_ps_scene_cb,
                   draw.constants_slot == 9u,
                   draw.constants_slot == 11u || draw.ps_clipmap_cb != nullptr,
                   draw.ps_lamp_srv != nullptr,
                   draw.pixel_shader == state.probe_ps);
  IssueReplayDrawWithState(context, call, shadow, shadow_cb_slot, scene_cb, draw, saved_state);
  saved_state.Restore();
}

// ---------------------------------------------------------------- lamp cache

inline uint64_t QuantizedLampKey(const falcom_world::game_lights::LightParamCpu& record) {
  // 1 cm position quantisation. The old 25 cm key merged a floor lamp with the spot cone above it, so two fixtures
  // shared one cache slot and whichever sample came second replaced the first.
  const auto quantize = [](float value, float scale) {
    return static_cast<int64_t>(std::llround(static_cast<double>(value) * scale));
  };
  const bool is_spot = record.spot_angle_inv > 0.f
      && (record.vec[0] * record.vec[0] + record.vec[1] * record.vec[1] + record.vec[2] * record.vec[2]) > 1e-6f;
  uint64_t key = 0x9E3779B97F4A7C15ull;
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.pos[0], 100.f)));
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.pos[1], 100.f)));
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.pos[2], 100.f)));
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(is_spot ? 1u : 0u));
  if (is_spot) {
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.vec[0], 16.f)));
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.vec[1], 16.f)));
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.vec[2], 16.f)));
  }
  return key;
}

inline void WipeLampCache() {
  WrvBackendState& state = g_backend;
  state.lamp_map.clear();
  state.lamp_upload_count = 0u;
  state.lamp_table_dirty = true;
  state.lamp_empty_samples = 0u;
  state.lamp_camera_valid = false;
  state.octant_clipmap_reset = true;
}

// Called at the lighting draw with t11 bound. Copies the game's (frustum-culled) lamp records into a staging buffer on a
// fast cadence. Parsing happens at present with a non-blocking Map.
inline void SampleLampBuffer(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  const auto& render = internal::g_render;
  // M2.5 lamp check: with the debug log on, every 120 frames copy dynamicLights_g and lightIndices_g on this same draw.
  // Both go to their own staging buffers and are polled non-blocking at present; the cache is never touched.
  if (g_diag_enabled.load(std::memory_order_relaxed) && state.frame_index % 120u == 0u && !state.lamp_check_pending) {
    std::string reason;
    const auto copy_buffer = [&](uint32_t reg, ID3D11Buffer*& staging, uint32_t& capacity, uint32_t& bytes,
                                 uint32_t stride, const char* missing) {
      ID3D11ShaderResourceView* srv = nullptr;
      context->PSGetShaderResources(reg, 1u, &srv);
      if (srv == nullptr) {
        reason = missing;
        return false;
      }
      ID3D11Resource* resource = nullptr;
      srv->GetResource(&resource);
      srv->Release();
      if (resource == nullptr) {
        reason = missing;
        return false;
      }
      D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      resource->GetType(&dimension);
      bool copied = false;
      if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER) {
        reason = "not_buffer";
      } else {
        D3D11_BUFFER_DESC desc = {};
        static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
        if (desc.StructureByteStride != stride) {
          reason = std::format("stride_{}", desc.StructureByteStride);
        } else if (desc.ByteWidth > 16u * 1024u * 1024u) {
          reason = std::format("bytes_{}", desc.ByteWidth);
        } else if (desc.ByteWidth == 0u) {
          reason = "empty";
        } else {
          ID3D11Device* device = nullptr;
          context->GetDevice(&device);
          if (device != nullptr && (staging == nullptr || capacity < desc.ByteWidth)) {
            ReleaseCom(staging);
            const D3D11_BUFFER_DESC staging_desc = {
                .ByteWidth = desc.ByteWidth,
                .Usage = D3D11_USAGE_STAGING,
                .BindFlags = 0u,
                .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
            };
            if (SUCCEEDED(device->CreateBuffer(&staging_desc, nullptr, &staging))) {
              capacity = desc.ByteWidth;
            }
          }
          if (device != nullptr) device->Release();
          if (staging != nullptr) {
            const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u,
                                   .right = desc.ByteWidth, .bottom = 1u, .back = 1u};
            context->CopySubresourceRegion(staging, 0u, 0u, 0u, 0u, resource, 0u, &box);
            bytes = desc.ByteWidth;
            copied = true;
          } else {
            reason = "staging";
          }
        }
      }
      resource->Release();
      return copied;
    };
    if (copy_buffer(falcom_world::game_lights::kLightingLightsRegister, state.lamp_check_lights_staging,
                    state.lamp_check_lights_capacity, state.lamp_check_lights_bytes,
                    falcom_world::game_lights::kLightParamBytes, "no_lights")
        && copy_buffer(falcom_world::game_lights::kLightingLightIndicesRegister, state.lamp_check_tiles_staging,
                       state.lamp_check_tiles_capacity, state.lamp_check_tiles_bytes,
                       falcom_world::game_lights::kLightIndexDataBytes, "no_tiles")) {
      state.lamp_check_pending = true;
      state.lamp_check_frame = state.frame_index;
      state.lamp_check = {};
      state.lamp_check.unavailable_reason = "pending";
    } else {
      state.lamp_check = {};
      state.lamp_check.unavailable_reason = reason.empty() ? "unavailable" : reason;
    }
  }
  if (render.camera_valid) {
    if (!state.lamp_camera_valid) {
      std::copy(std::begin(render.camera_pos), std::end(render.camera_pos), std::begin(state.lamp_camera));
      state.lamp_camera_valid = true;
    } else {
      const float dx = render.camera_pos[0] - state.lamp_camera[0];
      const float dy = render.camera_pos[1] - state.lamp_camera[1];
      const float dz = render.camera_pos[2] - state.lamp_camera[2];
      const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
      const float teleport_meters = state.tier == static_cast<uint32_t>(WrvTier::Custom)
          ? std::clamp(g_custom_applied.teleport_meters, 4.f, 64.f)
          : kWrvLampWipeMeters;
      if (distance > teleport_meters) {
        WipeLampCache();
        state.lamp_burst_frames = kWrvLampBurstFrames;
      } else if (distance > kWrvLampBurstMeters) {
        state.lamp_burst_frames = kWrvLampBurstFrames;
      }
      std::copy(std::begin(render.camera_pos), std::end(render.camera_pos), std::begin(state.lamp_camera));
    }
  }

  if (state.lamp_copy_pending) return;
  const bool burst = state.lamp_burst_frames != 0u;
  if (!burst && state.frame_index % kWrvLampSampleIntervalFrames != 0u) return;
  if (state.lamp_copy_frame == state.frame_index) return;
  // Reuse Extended Shadows' t11 staging readback when it has published a fresh snapshot recently.
  if (falcom_capture::HasRecentSceneLights(500u)) {
    state.lamp_copy_frame = state.frame_index;
    if (state.lamp_burst_frames != 0u) state.lamp_burst_frames -= 1u;
    return;
  }

  ID3D11ShaderResourceView* lights_srv = nullptr;
  context->PSGetShaderResources(falcom_world::game_lights::kLightingLightsRegister, 1u, &lights_srv);
  if (lights_srv == nullptr) return;
  ID3D11Resource* resource = nullptr;
  lights_srv->GetResource(&resource);
  lights_srv->Release();
  if (resource == nullptr) return;
  D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  resource->GetType(&dimension);
  if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
    D3D11_BUFFER_DESC desc = {};
    static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
    if (desc.ByteWidth != 0u) {
      ID3D11Device* device = nullptr;
      context->GetDevice(&device);
      if (state.lamp_staging == nullptr || state.lamp_staging_bytes < desc.ByteWidth) {
        ReleaseCom(state.lamp_staging);
        const D3D11_BUFFER_DESC staging_desc = {
            .ByteWidth = desc.ByteWidth,
            .Usage = D3D11_USAGE_STAGING,
            .BindFlags = 0u,
            .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
        };
        if (device != nullptr && SUCCEEDED(device->CreateBuffer(&staging_desc, nullptr, &state.lamp_staging))) {
          state.lamp_staging_bytes = desc.ByteWidth;
        }
      }
      if (device != nullptr) device->Release();
      if (state.lamp_staging != nullptr) {
        const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u,
                               .right = desc.ByteWidth, .bottom = 1u, .back = 1u};
        context->CopySubresourceRegion(state.lamp_staging, 0u, 0u, 0u, 0u, resource, 0u, &box);
        // The staging buffer is a high-water allocation, but only this copy's ByteWidth is a live sample. A smaller
        // dynamicLights_g rebound by the game leaves the tail stale, and the 30 s TTL would keep those ghosts forever.
        state.lamp_copied_bytes = desc.ByteWidth;
        state.lamp_copy_pending = true;
        state.lamp_map_pending = true;
        state.lamp_copy_frame = state.frame_index;
        if (state.lamp_burst_frames != 0u) state.lamp_burst_frames -= 1u;
      }
    }
  }
  resource->Release();
}

inline void PollLampReadback(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  // M2.5 lamp check poll: independent of the cache readback, so it also finishes when the cache sample was not due. The
  // check is a lambda so an unavailable staging copy returns from the check alone; the cache poll below always runs.
  const auto poll_lamp_check = [&state, context]() {
    if (!state.lamp_check_pending) return;
    D3D11_MAPPED_SUBRESOURCE lights_map = {};
    D3D11_MAPPED_SUBRESOURCE tiles_map = {};
    const HRESULT lights_result =
        context->Map(state.lamp_check_lights_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &lights_map);
    if (lights_result == DXGI_ERROR_WAS_STILL_DRAWING) return;
    if (lights_result != S_OK) {
      state.lamp_check_pending = false;
      state.lamp_check = {};
      state.lamp_check.unavailable_reason = "map_lights";
      return;
    }
    const HRESULT tiles_result =
        context->Map(state.lamp_check_tiles_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &tiles_map);
    if (tiles_result == DXGI_ERROR_WAS_STILL_DRAWING) {
      context->Unmap(state.lamp_check_lights_staging, 0u);
      return;
    }
    if (tiles_result != S_OK) {
      context->Unmap(state.lamp_check_lights_staging, 0u);
      state.lamp_check_pending = false;
      state.lamp_check = {};
      state.lamp_check.unavailable_reason = "map_tiles";
      return;
    }
    const auto* records = static_cast<const falcom_world::game_lights::LightParamCpu*>(lights_map.pData);
    const uint64_t record_count =
        state.lamp_check_lights_bytes / sizeof(falcom_world::game_lights::LightParamCpu);
    const auto* tiles = static_cast<const falcom_world::game_lights::LightIndexDataCpu*>(tiles_map.pData);
    const uint64_t tile_count = state.lamp_check_tiles_bytes / falcom_world::game_lights::kLightIndexDataBytes;

    // The referenced set comes from every tile's point and spot indices, counts clamped to the 63-slot arrays.
    std::vector<uint8_t> referenced(record_count, 0u);
    int32_t highest_referenced = -1;
    for (uint64_t tile_index = 0u; tile_index < tile_count; ++tile_index) {
      const auto& tile = tiles[tile_index];
      const uint32_t point_count = std::min(tile.point_count, 63u);
      for (uint32_t index = 0u; index < point_count; ++index) {
        const int32_t light = tile.point_indices[index];
        if (light < 0 || static_cast<uint64_t>(light) >= record_count) continue;
        referenced[static_cast<size_t>(light)] = 1u;
        highest_referenced = std::max(highest_referenced, light);
      }
      const uint32_t spot_count = std::min(tile.spot_count, 63u);
      for (uint32_t index = 0u; index < spot_count; ++index) {
        const int32_t light = tile.spot_indices[index];
        if (light < 0 || static_cast<uint64_t>(light) >= record_count) continue;
        referenced[static_cast<size_t>(light)] = 1u;
        highest_referenced = std::max(highest_referenced, light);
      }
    }

    // Camera frustum, extracted exactly as the lamp cache does, for the centre test.
    std::array<std::array<float, 4>, 6> planes = {};
    uint32_t plane_count = 0u;
    bool frustum_valid = internal::g_render.view_proj_valid;
    if (frustum_valid) {
      for (uint32_t plane_index = 0u; plane_index < 6u; ++plane_index) {
        std::array<float, 4> plane = {};
        if (plane_index == 4u) {
          std::memcpy(plane.data(), &internal::g_render.view_proj[8u], sizeof(plane));
        } else if (plane_index == 5u) {
          for (uint32_t element = 0u; element < 4u; ++element) {
            plane[element] = internal::g_render.view_proj[12u + element] - internal::g_render.view_proj[8u + element];
          }
        } else {
          const uint32_t column = plane_index >> 1u;
          const float sign = ((plane_index & 1u) == 0u ? 1.f : -1.f);
          for (uint32_t element = 0u; element < 4u; ++element) {
            plane[element] =
                internal::g_render.view_proj[12u + element] + sign * internal::g_render.view_proj[column * 4u + element];
          }
        }
        const float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
        if (length > 1e-6f) {
          for (auto& coefficient : plane) coefficient /= length;
          planes[plane_count] = plane;
          plane_count += 1u;
        } else if (plane_index < 4u || plane[3] < 0.f) {
          frustum_valid = false;
        }
      }
    }
    const bool camera_valid = internal::g_render.camera_valid;
    const std::array<float, 3> camera = {internal::g_render.camera_pos[0], internal::g_render.camera_pos[1],
                                         internal::g_render.camera_pos[2]};
    const auto in_view = [&](const falcom_world::game_lights::LightParamCpu& record) {
      if (!frustum_valid) return false;
      for (uint32_t plane_index = 0u; plane_index < plane_count; ++plane_index) {
        const auto& plane = planes[plane_index];
        if (plane[0] * record.pos[0] + plane[1] * record.pos[1] + plane[2] * record.pos[2] + plane[3] <= 0.f) {
          return false;
        }
      }
      return true;
    };
    const auto distance_to = [&](const falcom_world::game_lights::LightParamCpu& record) {
      if (!camera_valid) return 0.f;
      const float dx = record.pos[0] - camera[0];
      const float dy = record.pos[1] - camera[1];
      const float dz = record.pos[2] - camera[2];
      return std::sqrt(dx * dx + dy * dy + dz * dz);
    };

    WrvLampCheck check = {};
    check.frame = state.lamp_check_frame;
    check.available = true;
    std::vector<uint32_t> lit_indices;
    std::vector<int32_t> duplicate_of(record_count, -1);
    std::unordered_map<uint64_t, int32_t> seen;
    const auto quantize = [](float value) {
      return static_cast<int64_t>(std::llround(static_cast<double>(value) * 100.0));
    };
    for (uint64_t index = 0u; index < record_count; ++index) {
      const auto& record = records[index];
      const float color_max = std::max({record.color[0], record.color[1], record.color[2]});
      if (record.radius <= 0.f || color_max <= 0.f) continue;
      lit_indices.push_back(static_cast<uint32_t>(index));
      check.highest_lit = static_cast<int32_t>(index);
      const bool is_spot = record.spot_angle_inv > 0.f
          && (record.vec[0] * record.vec[0] + record.vec[1] * record.vec[1] + record.vec[2] * record.vec[2]) > 1e-6f;
      uint64_t key = 0x9E3779B97F4A7C15ull;
      key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.pos[0])));
      key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.pos[1])));
      key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(quantize(record.pos[2])));
      key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(is_spot ? 1u : 0u));
      const auto existing = seen.find(key);
      if (existing != seen.end()) {
        duplicate_of[static_cast<size_t>(index)] = existing->second;
      } else {
        seen.emplace(key, static_cast<int32_t>(index));
      }
    }
    check.lit = static_cast<uint32_t>(lit_indices.size());
    check.highest_referenced = highest_referenced;
    for (const uint32_t index : lit_indices) {
      const auto& record = records[index];
      const bool is_referenced = referenced[index] != 0u;
      if (is_referenced) {
        check.referenced += 1u;
      } else if (in_view(record)) {
        check.unreferenced_inside += 1u;
      } else {
        check.unreferenced_outside += 1u;
      }
      if (duplicate_of[index] >= 0) {
        check.duplicates += 1u;
        if (!is_referenced) check.duplicates_unreferenced += 1u;
      }
    }
    // Unreferenced lamps first, then referenced duplicates; both in record order, capped at 16 lines.
    for (uint32_t pass = 0u; pass < 2u && check.line_count < check.lines.size(); ++pass) {
      for (const uint32_t index : lit_indices) {
        if (check.line_count >= check.lines.size()) break;
        const auto& record = records[index];
        const bool is_referenced = referenced[index] != 0u;
        const bool is_duplicate = duplicate_of[index] >= 0;
        if (pass == 0u && is_referenced) continue;
        if (pass == 1u && (!is_duplicate || !is_referenced)) continue;
        check.lines[check.line_count] = {
            .index = static_cast<int32_t>(index),
            .referenced = is_referenced ? 1u : 0u,
            .in_view = in_view(record) ? 1u : 0u,
            .distance = distance_to(record),
            .radius = record.radius,
            .duplicate_of = duplicate_of[index],
        };
        check.line_count += 1u;
      }
    }
    state.lamp_check = check;
    state.lamp_check_pending = false;
    context->Unmap(state.lamp_check_tiles_staging, 0u);
    context->Unmap(state.lamp_check_lights_staging, 0u);
  };
  poll_lamp_check();
  std::vector<falcom_world::game_lights::LightParamCpu> shared_records;
  const bool using_shared_lights =
      falcom_capture::TryConsumeSceneLights(&state.shared_lights_version, &shared_records);
  const falcom_world::game_lights::LightParamCpu* records = nullptr;
  uint64_t record_count = 0u;
  if (using_shared_lights) {
    records = shared_records.data();
    record_count = static_cast<uint64_t>(shared_records.size());
  } else {
    if (!state.lamp_map_pending || state.lamp_staging == nullptr) return;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const HRESULT result = context->Map(state.lamp_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
    if (result != S_OK) {
      state.lamp_map_pending = false;
      state.lamp_copy_pending = false;
      return;
    }
    records = static_cast<const falcom_world::game_lights::LightParamCpu*>(mapped.pData);
    record_count = state.lamp_copied_bytes / sizeof(falcom_world::game_lights::LightParamCpu);
  }
  const uint64_t now = GetTickCount64();
  uint64_t lit = 0u;
  for (uint64_t index = 0u; index < record_count; ++index) {
    const auto& record = records[index];
    const float color_max = std::max({record.color[0], record.color[1], record.color[2]});
    if (record.radius <= 0.f || color_max <= 0.f) continue;
    lit += 1u;
    WrvBackendState::LampEntry entry = {};
    std::copy(std::begin(record.pos), std::end(record.pos), std::begin(entry.lamp.pos_radius));
    entry.lamp.pos_radius[3] = record.radius;
    std::copy(std::begin(record.color), std::end(record.color), std::begin(entry.lamp.color_attenuation));
    entry.lamp.color_attenuation[3] = record.attenuation;
    std::copy(std::begin(record.vec), std::end(record.vec), std::begin(entry.lamp.spot_dir_angle));
    const bool is_spot = record.spot_angle_inv > 0.f
        && (record.vec[0] * record.vec[0] + record.vec[1] * record.vec[1] + record.vec[2] * record.vec[2]) > 1e-6f;
    entry.lamp.spot_dir_angle[3] = is_spot ? record.spot_angle_inv : 0.f;
    entry.lamp.params[0] = record.attenuation_angle;
    entry.lamp.params[1] = record.radius_inv;
    entry.lamp.params[2] = record.translucency;
    entry.lamp.params[3] = is_spot ? 1.f : 0.f;
    const uint64_t key = QuantizedLampKey(record);
    // Merge a moving fixture into the slot it just moved out of. The 1 cm key keeps genuinely distinct fixtures apart,
    // but a lamp that moves more than a centimetre per sample would otherwise insert one live entry per sample and,
    // over the 30 s TTL, fill all 256 slots with a single mover's recent positions. Same-kind entries within 5 cm are
    // folded into this one, carrying last_seen forward so the merged slot keeps the age of the sample it replaces. An
    // entry already stamped by this poll is a different fixture sampled a moment ago, so it is never folded away.
    // A key the cache already holds cannot be a mover with a new slot, so the scan only runs for a key it does not hold:
    // the static lamps, which are most of the table, cost one hash lookup each.
    uint64_t last_seen = now;
    if (!state.lamp_map.contains(key)) {
      for (auto iterator = state.lamp_map.begin(); iterator != state.lamp_map.end();) {
        const WrvCachedLamp& existing = iterator->second.lamp;
        const float dx = existing.pos_radius[0] - record.pos[0];
        const float dy = existing.pos_radius[1] - record.pos[1];
        const float dz = existing.pos_radius[2] - record.pos[2];
        const bool merge = ((existing.params[3] > 0.5f) == is_spot)
            && iterator->second.last_seen_ms != now
            && dx * dx + dy * dy + dz * dz <= kWrvLampMergeMeters * kWrvLampMergeMeters;
        if (merge) {
          last_seen = std::max(last_seen, iterator->second.last_seen_ms);
          iterator = state.lamp_map.erase(iterator);
        } else {
          ++iterator;
        }
      }
    }
    entry.last_seen_ms = last_seen;
    state.lamp_map.insert_or_assign(key, entry);
  }
  state.lamp_last_poll_ms = now;
  state.lamp_lit_history[state.lamp_history_next] = static_cast<uint32_t>(lit);
  state.lamp_record_history[state.lamp_history_next] = static_cast<uint32_t>(record_count);
  state.lamp_history_next = (state.lamp_history_next + 1u) % static_cast<uint32_t>(state.lamp_lit_history.size());
  state.spike_frame.lamp_polled = true;

  if (lit == 0u && state.lamp_lit_samples != 0u) {
    state.lamp_empty_samples += 1u;
    if (state.lamp_empty_samples >= 2u) {
      WipeLampCache();
    }
  } else if (lit != 0u) {
    state.lamp_empty_samples = 0u;
  }
  state.lamp_lit_samples = static_cast<uint32_t>(lit);
  // The camera frustum, extracted exactly as wrv_report.hpp does from the same view-projection, lets an in-frustum lamp
  // that the engine no longer reports disappear after two polls instead of lingering for the whole 30 s TTL. A lamp
  // behind the camera or on the border is never "in frustum", so those keep the TTL and the tier reach test below.
  std::array<std::array<float, 4>, 6> planes = {};
  uint32_t plane_count = 0u;
  bool frustum_valid = lit != 0u && internal::g_render.view_proj_valid;
  if (frustum_valid) {
    for (uint32_t plane_index = 0u; plane_index < 6u; ++plane_index) {
      std::array<float, 4> plane = {};
      if (plane_index == 4u) {
        std::memcpy(plane.data(), &internal::g_render.view_proj[8u], sizeof(plane));
      } else if (plane_index == 5u) {
        for (uint32_t element = 0u; element < 4u; ++element) {
          plane[element] = internal::g_render.view_proj[12u + element] - internal::g_render.view_proj[8u + element];
        }
      } else {
        const uint32_t column = plane_index >> 1u;
        const float sign = ((plane_index & 1u) == 0u ? 1.f : -1.f);
        for (uint32_t element = 0u; element < 4u; ++element) {
          plane[element] = internal::g_render.view_proj[12u + element]
              + sign * internal::g_render.view_proj[column * 4u + element];
        }
      }
      const float length = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
      if (length > 1e-6f) {
        for (auto& coefficient : plane) coefficient /= length;
        planes[plane_count] = plane;
        plane_count += 1u;
      } else if (plane_index < 4u || plane[3] < 0.f) {
        // An infinite reverse-Z far plane has a zero normal and non-negative w; only a real degenerate plane rejects.
        frustum_valid = false;
      }
    }
  }
  // A lamp leaves when it has not been seen for the 30 s TTL, or when it is far enough away that its own radius cannot
  // reach the largest cascade. That limit is the largest cascade's half-diagonal at the active tier, grid * 0.5 *
  // voxel_size[last]: about 575 m Low, 863 m Mid, 2303 m High with the M3.7 volumes. A fixed distance would evict every
  // lamp that still lights the far cascade. A lamp sampled by this very poll is never evicted, so the reach test can
  // no longer insert and erase it in the same pass and flicker it every sample.
  const float grid_x = static_cast<float>(state.grid[0]);
  const float grid_y = static_cast<float>(state.grid[1]);
  const float grid_z = static_cast<float>(state.grid[2]);
  const float max_reach = std::sqrt(grid_x * grid_x + grid_y * grid_y + grid_z * grid_z) * 0.5f
      * (state.cascade_count != 0u ? state.voxel_size[state.cascade_count - 1u] : 1.f);
  for (auto iterator = state.lamp_map.begin(); iterator != state.lamp_map.end();) {
    WrvBackendState::LampEntry& entry = iterator->second;
    const bool fresh = entry.last_seen_ms == now;
    bool evict = !fresh && now - entry.last_seen_ms > kWrvLampTtlMs;
    if (!evict && !fresh && state.lamp_camera_valid) {
      const float dx = entry.lamp.pos_radius[0] - state.lamp_camera[0];
      const float dy = entry.lamp.pos_radius[1] - state.lamp_camera[1];
      const float dz = entry.lamp.pos_radius[2] - state.lamp_camera[2];
      const float reach = std::sqrt(dx * dx + dy * dy + dz * dz) - entry.lamp.pos_radius[3];
      evict = reach > max_reach;
    }
    if (!evict && !fresh && frustum_valid) {
      bool inside = true;
      for (uint32_t plane_index = 0u; plane_index < plane_count; ++plane_index) {
        const auto& plane = planes[plane_index];
        const float distance = plane[0] * entry.lamp.pos_radius[0] + plane[1] * entry.lamp.pos_radius[1]
            + plane[2] * entry.lamp.pos_radius[2] + plane[3];
        if (distance <= entry.lamp.pos_radius[3]) {
          inside = false;
          break;
        }
      }
      if (inside) {
        entry.frustum_miss_count = static_cast<uint8_t>(std::min<uint32_t>(entry.frustum_miss_count + 1u, 2u));
        evict = entry.frustum_miss_count >= 2u;
      } else {
        entry.frustum_miss_count = 0u;
      }
    }
    if (evict) {
      iterator = state.lamp_map.erase(iterator);
    } else {
      ++iterator;
    }
  }
  state.lamp_table_dirty = true;
  if (!using_shared_lights) {
    context->Unmap(state.lamp_staging, 0u);
    state.lamp_map_pending = false;
    state.lamp_copy_pending = false;
  }
}

inline void UploadLampTable(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  if (!state.lamp_table_dirty) return;
  state.lamp_upload_count = 0u;
  if (state.lamp_map.size() <= kWrvLampCapacity) {
    for (const auto& entry : state.lamp_map) {
      state.lamp_upload[state.lamp_upload_count] = entry.second.lamp;
      state.lamp_upload_count += 1u;
    }
  } else {
    // Over capacity the table keeps every fixture sampled by this poll ahead of the cached entries, so a mover's ghosts
    // can never displace a lamp the engine is lighting with right now. Within each group the score is the distance from
    // the camera minus the lamp's own radius, so a large lamp just outside the clipmap outranks a small one at the same
    // distance and an unordered_map iteration order cannot decide which light survives.
    std::vector<const WrvBackendState::LampEntry*> ranked;
    ranked.reserve(state.lamp_map.size());
    for (const auto& entry : state.lamp_map) ranked.push_back(&entry.second);
    const auto score = [&state](const WrvBackendState::LampEntry* entry) {
      if (!state.lamp_camera_valid) return 0.f;
      const float dx = entry->lamp.pos_radius[0] - state.lamp_camera[0];
      const float dy = entry->lamp.pos_radius[1] - state.lamp_camera[1];
      const float dz = entry->lamp.pos_radius[2] - state.lamp_camera[2];
      return std::sqrt(dx * dx + dy * dy + dz * dz) - entry->lamp.pos_radius[3];
    };
    std::nth_element(ranked.begin(), ranked.begin() + kWrvLampCapacity, ranked.end(),
                     [&state, &score](const WrvBackendState::LampEntry* left,
                                      const WrvBackendState::LampEntry* right) {
                       const bool left_live = left->last_seen_ms == state.lamp_last_poll_ms;
                       const bool right_live = right->last_seen_ms == state.lamp_last_poll_ms;
                       if (left_live != right_live) return left_live;
                       return score(left) < score(right);
                     });
    for (uint32_t index = 0u; index < kWrvLampCapacity; ++index) {
      state.lamp_upload[index] = ranked[index]->lamp;
    }
    state.lamp_upload_count = kWrvLampCapacity;
  }
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(state.lamp_buffer, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    std::memcpy(mapped.pData, state.lamp_upload.data(), state.lamp_upload_count * sizeof(WrvCachedLamp));
    context->Unmap(state.lamp_buffer, 0u);
    state.lamp_table_dirty = false;
  }
}

// ---------------------------------------------------------------- GPU passes

inline void BindComputeConstants(ID3D11DeviceContext* context, ID3D11Buffer* scene_cb) {
  std::array<ID3D11Buffer*, 2> wrv_constants = {g_backend.clipmap_cb, g_backend.pass_cb};
  context->CSSetConstantBuffers(11u, 2u, wrv_constants.data());
  if (scene_cb != nullptr) {
    context->CSSetConstantBuffers(0u, 1u, &scene_cb);
  }
}

// Lighting-draw inputs, already mapped onto the registers wrv_radiance.cs_5_0.hlsl declares (t0..t9). Slots a profile
// does not use stay null.
struct WrvLightingInputs {
  ID3D11ShaderResourceView* color = nullptr;
  ID3D11ShaderResourceView* mrt0 = nullptr;
  ID3D11ShaderResourceView* mrt1 = nullptr;
  ID3D11ShaderResourceView* mrt2 = nullptr;
  ID3D11ShaderResourceView* depth = nullptr;
  ID3D11ShaderResourceView* deferred = nullptr;
  ID3D11ShaderResourceView* shadow = nullptr;
  ID3D11ShaderResourceView* lamps = nullptr;
  ID3D11ShaderResourceView* lamp_tiles = nullptr;
  ID3D11ShaderResourceView* csm = nullptr;
  // M2.8b: the lighting draw's t17 environment cube, used as the sky's fallback. Optional, never required.
  ID3D11ShaderResourceView* env_cube = nullptr;
  ID3D11Buffer* scene_cb = nullptr;
};

inline void RunVoxelPasses(ID3D11DeviceContext* context, const WrvLightingInputs& inputs, uint32_t profile) {
  WrvBackendState& state = g_backend;
  // M3.9: a blend build needs D3D11 typed UAV loads for both variants and a weight below 1.00; the direct-write shaders
  // stay bound otherwise, so nothing here can disable WRV. b12 carries the weight in wrv_trace_state.z.
  const bool voxel_blend = state.typed_uav_load && state.inject_blend_cs != nullptr
      && state.relight_blend_cs != nullptr && g_voxel_blend < 1.f;
  state.voxel_blend_active = voxel_blend;
  const uint32_t voxel_blend_bits = std::bit_cast<uint32_t>((voxel_blend ? g_voxel_blend : 1.f));

  // Radiance.
  {
    PassBegin(context, profiler::WrvGpuRow::RADIANCE);
    std::array<ID3D11ShaderResourceView*, 10> srvs = {
        inputs.color, inputs.mrt0, inputs.mrt1, inputs.mrt2, inputs.depth,
        inputs.deferred, inputs.shadow, inputs.lamps, inputs.lamp_tiles, inputs.csm};
    std::array<ID3D11ShaderResourceView*, 6> faces = {state.bounce_srv[0], state.bounce_srv[1], state.bounce_srv[2],
                                                       state.bounce_srv[3], state.bounce_srv[4], state.bounce_srv[5]};
    context->CSSetShaderResources(0u, 10u, srvs.data());
    context->CSSetShaderResources(10u, 6u, faces.data());
    BindComputeConstants(context, inputs.scene_cb);
    WrvPassCb radiance_pass = {};
    radiance_pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
    UploadPassConstants(context, radiance_pass);
    // c3 tells the shader which executable's G-buffer decode to use (0 Sora 1st, 1 Sora 2nd, 2 Kai).
    const float bounce_gain = state.tier == static_cast<uint32_t>(WrvTier::Custom)
        ? std::clamp(g_custom_applied.bounce_gain, 0.f, 1.f)
        : 0.70f;
    const float constants[4] = {2.f, bounce_gain, 32.f, static_cast<float>(profile)};
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(state.radiance_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, constants, sizeof(constants));
      context->Unmap(state.radiance_cb, 0u);
      ID3D11Buffer* radiance_cb = state.radiance_cb;
      context->CSSetConstantBuffers(13u, 1u, &radiance_cb);
      context->CSSetSamplers(0u, 1u, &state.point_sampler);
      context->CSSetShader(state.radiance_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.radiance_uav, nullptr);
      context->Dispatch(CeilDiv(state.radiance_w, 8u), CeilDiv(state.radiance_h, 8u), 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetSamplers(0u, 1u, kNullSamplers);
    }
    context->CSSetShaderResources(0u, 10u, kNullSrvs);
    context->CSSetShaderResources(10u, 6u, kNullSrvs);
    PassEnd(context, profiler::WrvGpuRow::RADIANCE);
  }

  // Relight runs before inject: it reads the tier words and writes the six face mips, so injecting first would let the
  // relight overwrite fresh Tier-3 voxels whenever their slice came around. Each face texel carries un-premultiplied
  // radiance plus the surface's directional coverage, so six UAVs are enough and the opacity volume is gone.
  {
    std::array<ID3D11ShaderResourceView*, 4> srvs = {state.albedo_srv, state.normal_srv, nullptr, state.lamp_srv};
    std::array<ID3D11ShaderResourceView*, 6> faces = {state.bounce_srv[0], state.bounce_srv[1], state.bounce_srv[2],
                                                       state.bounce_srv[3], state.bounce_srv[4], state.bounce_srv[5]};
    std::array<ID3D11UnorderedAccessView*, 6> uavs = {
        state.face_mip_uav[0][0], state.face_mip_uav[1][0], state.face_mip_uav[2][0], state.face_mip_uav[3][0],
        state.face_mip_uav[4][0], state.face_mip_uav[5][0]};
    context->CSSetShaderResources(0u, 4u, srvs.data());
    context->CSSetShaderResources(10u, 6u, faces.data());
    // b0 carries the SH ambient probe and the scene shadow colour the sun term is scaled by.
    BindComputeConstants(context, inputs.scene_cb);
    ID3D11ComputeShader* relight_cs = (voxel_blend ? state.relight_blend_cs : state.relight_cs);
    context->CSSetShader(relight_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 6u, uavs.data(), nullptr);
    for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
      const uint32_t divisor = state.tier == static_cast<uint32_t>(WrvTier::Custom)
          ? (1u << static_cast<uint32_t>(std::clamp(g_custom_applied.relight_rate[cascade], 0.f, 3.f)))
          : ((state.tier == static_cast<uint32_t>(WrvTier::Low) || cascade != 0u) ? 4u : 2u);
      const uint32_t slices = std::max(1u, CeilDiv(state.grid[2], divisor));
      const uint32_t start = state.relight_cursor[cascade] < state.grid[2] ? state.relight_cursor[cascade] : 0u;
      const uint32_t count = std::min(slices, state.grid[2] - start);
      WrvPassCb pass = {};
      pass.state[0] = cascade;
      pass.state[1] = start;
      pass.state[2] = count;
      pass.trace_state[2] = voxel_blend_bits;
      UploadPassConstants(context, pass);
      PassBegin(context, static_cast<profiler::WrvGpuRow>(static_cast<uint32_t>(profiler::WrvGpuRow::RELIGHT_C0)
                                                          + cascade));
      context->Dispatch(CeilDiv(state.grid[0], 8u), CeilDiv(state.grid[1], 8u), count);
      PassEnd(context, static_cast<profiler::WrvGpuRow>(static_cast<uint32_t>(profiler::WrvGpuRow::RELIGHT_C0)
                                                       + cascade));
      state.relight_cursor[cascade] = (start + count) % state.grid[2];
      state.frame_relight_slices[cascade] += count;
    }
    context->CSSetUnorderedAccessViews(0u, 6u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 4u, kNullSrvs);
    context->CSSetShaderResources(10u, 6u, kNullSrvs);
  }

  // Inject: 8 UAVs, u0/u1 tier+normal, u2..u7 faces. The shader runs on the radiance grid (half the internal depth), so
  // the dispatch is sized from radiance_w/h and c3 of WrvPass tells it which executable's material flags to test.
  {
    PassBegin(context, profiler::WrvGpuRow::INJECT_GBUFFER);
    // M3.10: the key pass first elects one radiance texel per Tier-3 voxel, so inject's face writes no longer depend on
    // which covering texel ran last. Without the pass or its volume the flag stays 0 and t4 is unbound.
    const bool inject_key =
        state.inject_key_cs != nullptr && state.inject_key_srv != nullptr && state.inject_key_uav != nullptr;
    std::array<ID3D11UnorderedAccessView*, 8> uavs = {
        state.albedo_uav, state.normal_uav, state.face_mip_uav[0][0], state.face_mip_uav[1][0],
        state.face_mip_uav[2][0], state.face_mip_uav[3][0], state.face_mip_uav[4][0], state.face_mip_uav[5][0]};
    WrvPassCb pass = {};
    pass.flags[0] = inject_key ? 1u : 0u;
    pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
    pass.flags[2] = profile;
    // Tier-3 foliage voxels are skipped while WRV Foliage Exclusion is on, so AO and bounce never read a stale leaf.
    pass.flags[3] = g_ao_exclude_foliage >= 0.5f ? 1u : 0u;
    pass.trace_state[2] = voxel_blend_bits;
    UploadPassConstants(context, pass);
    if (inject_key) {
      const UINT key_clear[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
      context->ClearUnorderedAccessViewUint(state.inject_key_uav, key_clear);
      std::array<ID3D11ShaderResourceView*, 4> key_srvs = {
          inputs.depth, inputs.mrt0, inputs.color, state.radiance_srv};
      context->CSSetShaderResources(0u, 4u, key_srvs.data());
      BindComputeConstants(context, inputs.scene_cb);
      context->CSSetShader(state.inject_key_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.inject_key_uav, nullptr);
      context->Dispatch(CeilDiv(state.radiance_w, 8u), CeilDiv(state.radiance_h, 8u), 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 4u, kNullSrvs);
    }
    std::array<ID3D11ShaderResourceView*, 5> inject_srvs = {
        inputs.depth, inputs.mrt0, inputs.color, state.radiance_srv, inject_key ? state.inject_key_srv : nullptr};
    context->CSSetShaderResources(0u, 5u, inject_srvs.data());
    BindComputeConstants(context, inputs.scene_cb);
    ID3D11ComputeShader* inject_cs = (voxel_blend ? state.inject_blend_cs : state.inject_cs);
    context->CSSetShader(inject_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 8u, uavs.data(), nullptr);
    context->Dispatch(CeilDiv(state.radiance_w, 8u), CeilDiv(state.radiance_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 8u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 5u, kNullSrvs);
    PassEnd(context, profiler::WrvGpuRow::INJECT_GBUFFER);
  }

  // Aniso mips: one dispatch per face builds that face's mips 1 and 2 and writes mip 2 straight into the bounce texture.
  // Cascade 0 and cascade 1 (when present) are always refreshed and one rotating far cascade over 2..n-1 is added; a
  // cascade whose origin stepped this frame is added through aniso_dirty_mask. The active set is packed into clear_min and
  // state.z so the shader maps its dispatch slot back to a real cascade without dynamic indexing. A dispatch reads only its
  // own face's mip 0 (one SRV), so the working set is one face instead of six, and mip 2 no longer needs a
  // CopySubresourceRegion.
  {
    context->CSSetShader(state.aniso_cs, nullptr, 0u);
    const uint32_t all_mask = (1u << state.cascade_count) - 1u;
    uint32_t active_mask = state.aniso_dirty_mask & all_mask;
    if (state.tier == static_cast<uint32_t>(WrvTier::Custom)) {
      // Custom splits every cascade into always-refresh and round-robin; one round-robin cascade refreshes per frame,
      // starting at aniso_far_cursor so the default Custom rows cycle 1..n like the presets.
      uint32_t round_robin = 0u;
      for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
        if (g_custom_applied.mip_refresh[cascade] < 0.5f) {
          active_mask |= 1u << cascade;
        } else {
          round_robin |= 1u << cascade;
        }
      }
      if (round_robin != 0u) {
        for (uint32_t step = 0u; step < state.cascade_count; ++step) {
          const uint32_t cascade = (state.aniso_far_cursor + step) % state.cascade_count;
          if ((round_robin & (1u << cascade)) == 0u) continue;
          active_mask |= 1u << cascade;
          state.aniso_far_cursor = (cascade + 1u) % state.cascade_count;
          break;
        }
      }
    } else {
      // Presets refresh the near cascades every frame - C0 and C1 when present - because a sharp reflection samples
      // them, and rotate one far cascade over 2..n-1 so the far end still catches up.
      active_mask |= 1u;
      if (state.cascade_count > 1u) {
        active_mask |= 1u << 1u;
      }
      if (state.cascade_count > 2u) {
        const uint32_t far_count = state.cascade_count - 2u;
        const uint32_t far_index = (state.aniso_far_cursor - 1u) % far_count;
        active_mask |= 1u << (2u + far_index);
        state.aniso_far_cursor = ((far_index + 1u) % far_count) + 1u;
      }
    }
    state.aniso_dirty_mask = 0u;
    uint32_t active[kMaxWrvCascades] = {};
    uint32_t active_count = 0u;
    for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
      if ((active_mask & (1u << cascade)) == 0u) continue;
      active[active_count] = cascade;
      active_count += 1u;
    }
    const uint32_t mip1_width = std::max(1u, state.grid[0] >> 1u);
    const uint32_t mip1_height = std::max(1u, state.grid[1] >> 1u);
    const uint32_t mip1_depth = std::max(1u, state.grid[2] >> 1u);
    BindComputeConstants(context, nullptr);
    state.frame_mips_refreshed = active_count;
    for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
      WrvPassCb pass = {};
      pass.state[2] = active_count;
      pass.state[3] = face;
      // clear_min carries slots 0..3 and clear_extent slots 4..7; wrv_aniso_mips maps both rows back to cascades.
      for (uint32_t index = 0u; index < active_count; ++index) {
        if (index < 4u) {
          pass.clear_min[index] = static_cast<int32_t>(active[index]);
        } else {
          pass.clear_extent[index - 4u] = static_cast<int32_t>(active[index]);
        }
      }
      UploadPassConstants(context, pass);
      context->CSSetShaderResources(0u, 1u, &state.face_mip0_srv[face]);
      std::array<ID3D11UnorderedAccessView*, 3> uavs = {
          state.face_mip_uav[face][1], state.face_mip_uav[face][2], state.bounce_uav[face]};
      context->CSSetUnorderedAccessViews(0u, 3u, uavs.data(), nullptr);
      const profiler::WrvGpuRow mip_row =
          static_cast<profiler::WrvGpuRow>(static_cast<uint32_t>(profiler::WrvGpuRow::ANISO_MIP_POS_X) + face);
      PassBegin(context, mip_row);
      context->Dispatch(CeilDiv(mip1_width, 4u), CeilDiv(mip1_height, 4u), CeilDiv(mip1_depth * active_count, 4u));
      PassEnd(context, mip_row);
      context->CSSetUnorderedAccessViews(0u, 3u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 1u, kNullSrvs);
    }
  }
}

inline void RunDebugPass(ID3D11DeviceContext* context, const WrvLightingInputs& inputs, uint32_t view,
                         ID3D11ShaderResourceView* gi_raw, ID3D11ShaderResourceView* ao_raw,
                         ID3D11ShaderResourceView* gi, ID3D11ShaderResourceView* ao_sky,
                         ID3D11ShaderResourceView* sky_open, ID3D11ShaderResourceView* refl_guide,
                         ID3D11ShaderResourceView* refl_trace, ID3D11ShaderResourceView* refl_final,
                         ID3D11ShaderResourceView* refl_source, ID3D11ShaderResourceView* refl_water,
                         ID3D11ShaderResourceView* refl_cache) {
  WrvBackendState& state = g_backend;
  if (view == 0u || state.debug_uav == nullptr) return;
  // t7 carries the raw AO for the raymarch view and the trace's sky openness for the Sky Light view; no view reads both.
  std::array<ID3D11ShaderResourceView*, 10> first = {
      state.albedo_srv,
      state.normal_srv,
      nullptr,
      inputs.depth,
      state.radiance_srv,
      state.octant_srv,
      gi_raw,
      (view == static_cast<uint32_t>(WrvDebugView::SKY_LIGHT) ? sky_open : ao_raw),
      gi,
      ao_sky,
  };
  std::array<ID3D11ShaderResourceView*, 6> faces = {state.face_srv[0], state.face_srv[1], state.face_srv[2],
                                                    state.face_srv[3], state.face_srv[4], state.face_srv[5]};
  WrvPassCb pass = {};
  pass.flags[0] = view;
  pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  // M2.2: bit 0 tells View 7 that the raw GI is a packed SH L0 coefficient and needs the isotropic scale.
  pass.flags[2] = 1u;
  UploadPassConstants(context, pass);
  context->CSSetShaderResources(0u, 10u, first.data());
  context->CSSetShaderResources(10u, 6u, faces.data());
  std::array<ID3D11ShaderResourceView*, 3> reflections = {refl_guide, refl_trace, refl_final};
  context->CSSetShaderResources(16u, 3u, reflections.data());
  context->CSSetShaderResources(19u, 1u, &refl_source);
  context->CSSetShaderResources(20u, 1u, &refl_water);
  // M3.21: view 18 reads the per-pixel cache lookup, the only view that samples it.
  if (view == static_cast<uint32_t>(WrvDebugView::REFLECTION_CACHE)) {
    context->CSSetShaderResources(21u, 1u, &refl_cache);
  }
  // M3.22: views 19..20 read the front probe and its constants. With no valid front probe the shader paints magenta and
  // never loads the texture, so a null t22 is harmless. M3.23b: view 22 adds the probe's colour cube at t23 on top of the
  // same panorama.
  const bool view_probe = view == static_cast<uint32_t>(WrvDebugView::PROBE_COVERAGE)
      || view == static_cast<uint32_t>(WrvDebugView::PROBE_PANORAMA)
      || view == static_cast<uint32_t>(WrvDebugView::PROBE_COLOUR);
  const bool view_probe_colour = view == static_cast<uint32_t>(WrvDebugView::PROBE_COLOUR);
  if (view_probe) {
    context->CSSetConstantBuffers(9u, 1u, &state.probe_cb);
    context->CSSetShaderResources(22u, 1u, &state.probe_srv[0]);
  }
  if (view_probe_colour) {
    context->CSSetShaderResources(23u, 1u, &state.probe_colour_srv[0]);
  }
  // M4.2d: the Forward Reflection view inspects the traced character (t24) and glass (t25) targets directly.
  const bool view_forward_refl = view == static_cast<uint32_t>(WrvDebugView::FORWARD_REFLECTION);
  if (view_forward_refl) {
    std::array<ID3D11ShaderResourceView*, 2> forward_views = {g_forward.frr_char.srv, g_forward.frr_glass.srv};
    context->CSSetShaderResources(24u, 2u, forward_views.data());
  }
  BindComputeConstants(context, inputs.scene_cb);
  context->CSSetShader(state.debug_cs, nullptr, 0u);
  context->CSSetUnorderedAccessViews(0u, 1u, &state.debug_uav, nullptr);
  PassBegin(context, profiler::WrvGpuRow::DEBUG_VIEW);
  context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
  PassEnd(context, profiler::WrvGpuRow::DEBUG_VIEW);
  context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
  context->CSSetShaderResources(0u, 10u, kNullSrvs);
  context->CSSetShaderResources(10u, 6u, kNullSrvs);
  context->CSSetShaderResources(16u, 3u, kNullSrvs);
  context->CSSetShaderResources(19u, 1u, kNullSrvs);
  context->CSSetShaderResources(20u, 1u, kNullSrvs);
  if (view == static_cast<uint32_t>(WrvDebugView::REFLECTION_CACHE)) {
    context->CSSetShaderResources(21u, 1u, kNullSrvs);
  }
  if (view_probe) {
    context->CSSetShaderResources(22u, 1u, kNullSrvs);
  }
  if (view_probe_colour) {
    context->CSSetShaderResources(23u, 1u, kNullSrvs);
  }
  if (view_forward_refl) {
    context->CSSetShaderResources(24u, 2u, kNullSrvs);
  }
}

// M2.1: one AO cone dispatch. Quality maps 0 = Low, 1 = Mid, 2 = High: 3/4/6 cones, 8/10/12 steps, tan
// 0.75/0.65/0.55. `isfast_noise` is bound at t2 when the AO IS-FAST toggle has a usable volume.
inline void RunDiffuseAoPass(ID3D11DeviceContext* context, const WrvLightingInputs& inputs, uint32_t ao_quality,
                             uint32_t divisor, ID3D11ShaderResourceView* isfast_noise) {
  WrvBackendState& state = g_backend;
  if (state.diffuse_ao_cs == nullptr || state.cone_cb == nullptr || state.raw_ao_uav == nullptr) return;
  // Cone presets, indexed by the clamped quality (Low, Mid, High).
  static constexpr uint32_t kAoCones[3] = {3u, 4u, 6u};
  static constexpr uint32_t kAoSteps[3] = {8u, 10u, 12u};
  static constexpr float kAoTanHalf[3] = {0.75f, 0.65f, 0.55f};
  // Detail AO presets, indexed the same way: screen-space slices and taps per side.
  static constexpr uint32_t kAoDetailSlices[3] = {1u, 2u, 2u};
  static constexpr uint32_t kAoDetailSteps[3] = {3u, 3u, 4u};
  const uint32_t ao_preset = std::min(ao_quality, 2u);

  const uint32_t trace_w = state.ao_w;
  const uint32_t trace_h = state.ao_h;
  if (trace_w == 0u || trace_h == 0u) return;

  WrvConeCb cone = {};
  cone.dims[0] = trace_w;
  cone.dims[1] = trace_h;
  // M2.7d character AO: the amounts the AO pass applies to character pixels, independent of the world Detail AO slider.
  cone.dims[2] = std::bit_cast<uint32_t>((g_char_ao >= 0.5f && g_char_macro_ao >= 0.5f)
                                             ? std::clamp(g_char_macro_ao_strength, 0.f, 1.f)
                                             : 0.f);
  cone.dims[3] = std::bit_cast<uint32_t>((g_char_ao >= 0.5f && g_char_micro_ao >= 0.5f)
                                             ? std::clamp(g_char_micro_ao_strength, 0.f, 1.f)
                                             : 0.f);
  cone.lists[0] = static_cast<float>(kAoCones[ao_preset]);
  cone.lists[1] = static_cast<float>(kAoSteps[ao_preset]);
  cone.lists[2] = std::clamp(g_cone_normal_bias, 0.f, 8.f);
  cone.lists[3] = static_cast<float>(static_cast<uint32_t>(g_game_profile) - 1u);
  cone.flags[0] = internal::g_render.depth_inverted ? 1u : 0u;
  cone.flags[1] = isfast_noise != nullptr ? 1u : 0u;
  cone.flags[2] = 1u;
  cone.flags[3] = static_cast<uint32_t>(state.frame_index);
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (FAILED(context->Map(state.cone_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) return;
  std::memcpy(mapped.pData, &cone, sizeof(cone));
  context->Unmap(state.cone_cb, 0u);

  WrvPassCb pass = {};
  pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  pass.trace_state[0] = divisor;
  pass.trace_state[1] = g_ao_exclude_foliage >= 0.5f ? 1u : 0u;
  pass.ao_params[0] = std::clamp(g_ao_radius, 0.5f, 12.f);
  pass.ao_params[1] = std::clamp(g_ao_falloff_power, 0.f, 8.f);
  pass.ao_params[2] = std::clamp(g_ao_foliage_value, 0.f, 1.f);
  pass.ao_params[3] = kAoTanHalf[ao_preset] * std::clamp(g_ao_cone_aperture_scale, 0.1f, 4.f);
  pass.micro_params[0] = std::clamp(g_ao_detail, 0.f, 1.f);
  pass.micro_params[1] = std::clamp(g_ao_detail_radius, 0.1f, 1.f);
  pass.micro_params[2] = static_cast<float>(kAoDetailSlices[ao_preset]);
  pass.micro_params[3] = static_cast<float>(kAoDetailSteps[ao_preset]);
  UploadPassConstants(context, pass);

  std::array<ID3D11ShaderResourceView*, 2> first = {inputs.depth, inputs.mrt0};
  std::array<ID3D11ShaderResourceView*, 6> faces = {state.face_srv[0], state.face_srv[1], state.face_srv[2],
                                                    state.face_srv[3], state.face_srv[4], state.face_srv[5]};
  context->CSSetShaderResources(0u, 2u, first.data());
  context->CSSetShaderResources(2u, 1u, &isfast_noise);
  context->CSSetShaderResources(10u, 6u, faces.data());
  ID3D11Buffer* cone_cb = state.cone_cb;
  context->CSSetConstantBuffers(10u, 1u, &cone_cb);
  BindComputeConstants(context, inputs.scene_cb);
  context->CSSetSamplers(0u, 1u, &state.face_sampler);
  context->CSSetShader(state.diffuse_ao_cs, nullptr, 0u);
  context->CSSetUnorderedAccessViews(0u, 1u, &state.raw_ao_uav, nullptr);
  context->Dispatch(CeilDiv(trace_w, 8u), CeilDiv(trace_h, 8u), 1u);
  context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
  context->CSSetSamplers(0u, 1u, kNullSamplers);
  context->CSSetShaderResources(0u, 2u, kNullSrvs);
  context->CSSetShaderResources(2u, 1u, kNullSrvs);
  context->CSSetShaderResources(10u, 6u, kNullSrvs);
  if (isfast_noise != nullptr) state.isfast_noise_bound = true;
}

// Allocates the slim AO chain at the current AO resolution. The history pair is always present; the a-trous ping-pong
// pair only exists while the spatial filter runs, and the full-resolution output only while AO traces at 1/2. A change
// in either condition releases and rebuilds the chain, so history never survives a resolution or filter switch.
inline bool EnsureAoChain(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t divisor, uint32_t iterations) {
  WrvBackendState& state = g_backend;
  if (state.ao_w == 0u || state.ao_h == 0u) return false;
  const bool want_ping = iterations > 0u;
  const bool want_output = divisor == 2u;
  if (state.ao_history[0].texture != nullptr && state.ao_ping_allocated == want_ping
      && state.ao_output_allocated == want_output) {
    return true;
  }
  ReleaseAoChain(state);
  const auto fail = [&state]() {
    RecordInitFailure("ao_chain", E_FAIL);
    ReleaseAoChain(state);
    return false;
  };
  uint64_t bytes = 0u;
  for (uint32_t slot = 0u; slot < 2u; ++slot) {
    if (!CreateWrvScreenTexture(device, state.ao_w, state.ao_h, DXGI_FORMAT_R16G16B16A16_FLOAT, state.ao_history[slot])
        || !CreateWrvScreenTexture(device, state.ao_w, state.ao_h, DXGI_FORMAT_R16G16_SNORM, state.ao_normal[slot])) {
      return fail();
    }
  }
  bytes += static_cast<uint64_t>(state.ao_w) * state.ao_h * (8u + 4u) * 2u;
  if (want_ping) {
    for (uint32_t slot = 0u; slot < 2u; ++slot) {
      if (!CreateWrvScreenTexture(device, state.ao_w, state.ao_h, DXGI_FORMAT_R16G16_FLOAT, state.ao_ping[slot])) {
        return fail();
      }
    }
    bytes += static_cast<uint64_t>(state.ao_w) * state.ao_h * 4u * 2u;
  }
  if (want_output) {
    if (!CreateWrvScreenTexture(device, state.screen_w, state.screen_h, DXGI_FORMAT_R16G16_FLOAT, state.ao_output)) {
      return fail();
    }
    bytes += static_cast<uint64_t>(state.screen_w) * state.screen_h * 4u;
  }
  // A fresh allocation has no defined contents; seed every channel with its neutral value so frame 0 is unoccluded
  // instead of reading garbage.
  const FLOAT neutral[4] = {1.f, 1.f, 0.f, 0.f};
  const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
  for (auto& slot : state.ao_history) context->ClearUnorderedAccessViewFloat(slot.uav, neutral);
  for (auto& slot : state.ao_normal) context->ClearUnorderedAccessViewFloat(slot.uav, zero);
  for (auto& slot : state.ao_ping) {
    if (slot.uav != nullptr) context->ClearUnorderedAccessViewFloat(slot.uav, neutral);
  }
  if (state.ao_output.uav != nullptr) context->ClearUnorderedAccessViewFloat(state.ao_output.uav, neutral);
  state.ao_denoise_bytes = bytes;
  state.ao_history_index = 0u;
  state.ao_history_state = {};
  state.ao_ping_allocated = want_ping;
  state.ao_output_allocated = want_output;
  return true;
}

// Allocates the M2.2 SH chain at the current internal depth size. `sh_levels = log2(gi_divisor)` mips start at 1/2
// resolution, so 1/2 runs one level, 1/4 two, 1/8 three and 1/16 four. A change in size, packing or temporal state
// releases and rebuilds the whole chain, and the chain only exists while GI runs.
inline bool EnsureShChain(ID3D11Device* device, uint32_t gi_divisor, bool luma_l1, bool temporal) {
  WrvBackendState& state = g_backend;
  if (state.screen_w == 0u || state.screen_h == 0u) return false;
  uint32_t levels = 0u;
  for (uint32_t divisor = gi_divisor; divisor > 1u; divisor >>= 1u) levels += 1u;
  levels = std::clamp(levels, 1u, kWrvShMaxLevels);
  const uint32_t width = std::max(1u, state.screen_w >> 1);
  const uint32_t height = std::max(1u, state.screen_h >> 1);
  if (state.dn_pyramid.texture != nullptr && state.sh_w == width && state.sh_h == height
      && state.sh_levels == levels && state.sh_luma_l1 == luma_l1 && state.sh_history_allocated == temporal) {
    return true;
  }
  ReleaseShChain(state);
  const auto fail = [&state]() {
    RecordInitFailure("sh_chain", E_FAIL);
    ReleaseShChain(state);
    return false;
  };
  if (!CreatePyramid(device, width, height, levels, DXGI_FORMAT_R16G16B16A16_FLOAT, state.dn_pyramid)
      || !CreatePyramid(device, width, height, levels, DXGI_FORMAT_R16G16B16A16_FLOAT, state.sh_pyramid[0])
      || !CreatePyramid(device, width, height, levels,
                          luma_l1 ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT, state.sh_pyramid[1])) {
    return fail();
  }
  if (!luma_l1 && !CreatePyramid(device, width, height, levels, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                   state.sh_pyramid[2])) {
    return fail();
  }
  if (!CreateWrvScreenTexture(device, state.screen_w, state.screen_h, DXGI_FORMAT_R16G16B16A16_FLOAT, state.sh_gi_out)) {
    return fail();
  }
  // M2.6 probe coverage rides the same mips as the SH pyramid; the fused output needs its .a for it.
  if (!CreatePyramid(device, width, height, levels, DXGI_FORMAT_R16_FLOAT, state.sh_coverage)) {
    return fail();
  }
  // Every mip of the depth-normal pyramid and every mip of the SH pyramid is fully written before it is read, so no
  // clear is needed and a fresh chain costs no GPU wait.
  uint64_t bytes = Bytes3D(width, height, 1u, levels, 8u);                       // dn pyramid
  bytes += Bytes3D(width, height, 1u, levels, 8u);                               // SH L0
  bytes += Bytes3D(width, height, 1u, levels, luma_l1 ? 4u : 8u);                // SH L1
  if (!luma_l1) bytes += Bytes3D(width, height, 1u, levels, 8u);                 // SH extra target
  bytes += Bytes3D(width, height, 1u, levels, 2u);                               // probe coverage
  bytes += static_cast<uint64_t>(state.screen_w) * state.screen_h * 8u;          // fused full-resolution output
  const uint32_t trace_w = std::max(1u, width >> (levels - 1u));
  const uint32_t trace_h = std::max(1u, height >> (levels - 1u));
  if (temporal) {
    for (uint32_t slot = 0u; slot < 2u; ++slot) {
      if (!CreatePyramid(device, trace_w, trace_h, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT, state.sh_history[0][slot])
          || !CreatePyramid(device, trace_w, trace_h, 1u,
                              luma_l1 ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT,
                              state.sh_history[1][slot])
          || (!luma_l1
              && !CreatePyramid(device, trace_w, trace_h, 1u, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                  state.sh_history[2][slot]))
          || !CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                     state.sh_history_guide[slot])
          || !CreatePyramid(device, trace_w, trace_h, 1u, DXGI_FORMAT_R16_FLOAT, state.sh_coverage_history[slot])) {
        return fail();
      }
    }
    // Color L1 allocates three SH targets (8 bytes per texel each); Luma L1 allocates two (8 + 4). Both add the RGBA16F
    // guide, the R16 coverage history and both ping-pong slots.
    bytes += static_cast<uint64_t>(trace_w) * trace_h * (luma_l1 ? 22u : 34u) * 2u;
  }
  state.sh_w = width;
  state.sh_h = height;
  state.sh_levels = levels;
  state.sh_luma_l1 = luma_l1;
  state.sh_history_index = 0u;
  state.sh_history_allocated = temporal;
  state.sh_history_state = {};
  state.sh_pyramid_bytes = bytes;
  state.vram_bytes += bytes;
  return true;
}

// M2.8b debug view: the trace's cosine-weighted sky openness at trace resolution. Allocated only while the Sky Light view
// is selected, so normal play pays nothing for it; the SH chain release drops it with the rest.
inline void EnsureSkyOpenTarget(ID3D11Device* device, bool wanted) {
  WrvBackendState& state = g_backend;
  if (!wanted) {
    ReleaseWrvScreenTexture(state.sky_open);
    state.vram_bytes =
        state.vram_bytes >= state.sky_open_bytes ? state.vram_bytes - state.sky_open_bytes : 0u;
    state.sky_open_bytes = 0u;
    return;
  }
  if (state.sky_open.texture != nullptr || device == nullptr || state.sh_levels == 0u) return;
  const uint32_t trace_w = std::max(1u, state.sh_w >> (state.sh_levels - 1u));
  const uint32_t trace_h = std::max(1u, state.sh_h >> (state.sh_levels - 1u));
  if (!CreateWrvScreenTexture(device, trace_w, trace_h, DXGI_FORMAT_R16_FLOAT, state.sky_open)) {
    RecordInitFailure("sky_open", E_FAIL);
    return;
  }
  state.sky_open_bytes = static_cast<uint64_t>(trace_w) * trace_h * 2u;
  state.vram_bytes += state.sky_open_bytes;
}

// Runs the M2.2 Order-1 SH chain for one lighting draw: the packed depth-normal pyramid, one trace at the coarsest
// level, the SH temporal reprojection, then the progressive upsample down to 1/2 fused with the full-resolution
// evaluation. Four timing windows, one per pipeline step, with every bind unbound between dispatches.
inline void RunGiShChain(ID3D11DeviceContext* context, const WrvLightingInputs& inputs, uint32_t gi_quality,
                         uint32_t gi_divisor, bool luma_l1, const WrvTemporalInputs& temporal, bool motion_ok) {
  WrvBackendState& state = g_backend;
  if (state.sh_cb == nullptr || state.dn_pyramid.texture == nullptr || state.gi_dn_cs == nullptr
      || state.gi_sh_trace_cs == nullptr || state.gi_sh_upsample_cs == nullptr || state.gi_sh_eval_cs == nullptr
      || state.sh_gi_out.srv == nullptr || state.sh_coverage.texture == nullptr || state.sh_levels == 0u) {
    return;
  }
  const uint32_t levels = state.sh_levels;
  const uint32_t trace_mip = levels - 1u;
  const auto mip_dim = [](uint32_t base, uint32_t mip) { return std::max(1u, base >> mip); };
  const bool temporal_on = g_gi_temporal >= 0.5f && state.sh_history_allocated && state.gi_sh_temporal_cs != nullptr;
  const bool temporal_active = temporal_on && motion_ok;
  const bool isfast = temporal_active && g_gi_sh_isfast >= 0.5f && temporal.isfast_noise.handle != 0u;
  // Cone presets indexed by the clamped quality (Low, Mid, High). The SH sets are denser than M2.1's hemisphere sets
  // because Order-1 SH needs a smoother directional estimate than a single isotropic colour.
  static constexpr uint32_t kShCones[3] = {6u, 8u, 12u};
  static constexpr uint32_t kShSteps[3] = {12u, 16u, 20u};
  static constexpr float kShTanHalf[3] = {0.70f, 0.58f, 0.48f};
  const uint32_t preset = std::min(gi_quality, 2u);

  const int downsample_mode =
      static_cast<int>(std::lround(std::isfinite(g_gi_downsample_mode) ? g_gi_downsample_mode : 0.f));
  const uint32_t base_flags = (luma_l1 ? kWrvShFlagLumaL1 : 0u)
                              | ((static_cast<uint32_t>(std::clamp(downsample_mode, 0, 2)) << kWrvShFlagDownsampleShift)
                                 & kWrvShFlagDownsampleMask)
                              | (g_gi_sh_calibration >= 0.5f ? kWrvShFlagPaperRaw : 0u)
                              | (internal::g_render.depth_inverted ? kWrvShFlagDepthInverted : 0u);
  WrvShCb cb = {};
  cb.flags[1] = kShCones[preset];
  cb.flags[2] = kShSteps[preset];
  cb.flags[3] = static_cast<uint32_t>(state.frame_index);
  cb.trace[0] = kShTanHalf[preset] * std::clamp(g_gi_cone_aperture_scale, 0.1f, 4.f);
  cb.trace[1] = state.max_reach_m * std::clamp(g_gi_max_distance, 0.1f, 4.f);
  cb.trace[2] = std::clamp(g_cone_normal_bias, 0.f, 8.f);
  cb.trace[3] = std::clamp(g_gi_sh_deringing, 0.f, 1.f);
  cb.upscale[0] = std::clamp(g_gi_upscale_normal_power, 1.f, 32.f);
  cb.upscale[1] = std::clamp(g_gi_upscale_depth_epsilon, 0.00001f, 0.05f);
  // 256 m of linear view distance maps to 1.0, which keeps FP16's relative precision uniform over the whole frustum.
  cb.upscale[2] = 1.f / 256.f;
  // M2.8b sky lighting: the resolved sky and the game's environment cube are both optional. The host writes 0 strength and
  // 0 replace without a resolved sky, and 0 fallback without a bound cube, so the trace skips the fetch entirely and Off
  // stays numerically identical to the pre-sky chain.
  const auto sanitize = [](float value, float low, float high, float fallback) {
    return std::clamp(std::isfinite(value) ? value : fallback, low, high);
  };
  const bool sky_on = g_sky_light >= 0.5f && state.sky_resolved.srv != nullptr;
  const float sky_fallback = (sky_on && g_sky_fallback >= 0.5f && inputs.env_cube != nullptr)
      ? sanitize(g_sky_fallback_strength, 0.f, 4.f, 1.f)
      : 0.f;
  cb.upscale[3] = sky_fallback;
  cb.sky[0] = sky_on ? sanitize(g_sky_light_strength, 0.f, 4.f, 1.f) : 0.f;
  cb.sky[1] = sky_on ? sanitize(g_sky_light_replace, 0.f, 1.f, 0.5f) : 0.f;
  cb.sky[2] = sanitize(g_sky_light_saturation, 0.f, 2.f, 1.f);
  cb.sky[3] = sanitize(g_sky_occlusion, 1.f, 8.f, 2.f);
  const bool sky_open_view =
      RequestedDebugView() == static_cast<uint32_t>(WrvDebugView::SKY_LIGHT) && state.sky_open.uav != nullptr;

  BindComputeConstants(context, inputs.scene_cb);
  const auto upload = [context, &cb](uint32_t dst_w, uint32_t dst_h, uint32_t src_w, uint32_t src_h,
                                     uint32_t flags) {
    WrvShCb staged = cb;
    staged.dims[0] = dst_w;
    staged.dims[1] = dst_h;
    staged.dims[2] = src_w;
    staged.dims[3] = src_h;
    staged.flags[0] = flags;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(g_backend.sh_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, &staged, sizeof(staged));
      context->Unmap(g_backend.sh_cb, 0u);
    }
    ID3D11Buffer* sh_cb = g_backend.sh_cb;
    context->CSSetConstantBuffers(10u, 1u, &sh_cb);
  };

  PassBegin(context, profiler::WrvGpuRow::GI_DOWNSAMPLE);
  for (uint32_t mip = 0u; mip < levels; ++mip) {
    const bool from_gbuffer = mip == 0u;
    const uint32_t dst_w = mip_dim(state.sh_w, mip);
    const uint32_t dst_h = mip_dim(state.sh_h, mip);
    const uint32_t src_w = from_gbuffer ? state.screen_w : mip_dim(state.sh_w, mip - 1u);
    const uint32_t src_h = from_gbuffer ? state.screen_h : mip_dim(state.sh_h, mip - 1u);
    upload(dst_w, dst_h, src_w, src_h, base_flags | (from_gbuffer ? kWrvShFlagDownsampleFromGbuf : 0u));
    std::array<ID3D11ShaderResourceView*, 2> srvs = {from_gbuffer ? inputs.depth : state.dn_pyramid.srv[mip - 1u],
                                                     from_gbuffer ? inputs.mrt0 : nullptr};
    ID3D11UnorderedAccessView* uav = state.dn_pyramid.uav[mip];
    context->CSSetShaderResources(0u, 2u, srvs.data());
    context->CSSetUnorderedAccessViews(0u, 1u, &uav, nullptr);
    context->CSSetShader(state.gi_dn_cs, nullptr, 0u);
    context->Dispatch(CeilDiv(dst_w, 8u), CeilDiv(dst_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 2u, kNullSrvs);
  }
  PassEnd(context, profiler::WrvGpuRow::GI_DOWNSAMPLE);

  {
    PassBegin(context, profiler::WrvGpuRow::GI_SH_TRACE);
    const uint32_t trace_w = mip_dim(state.sh_w, trace_mip);
    const uint32_t trace_h = mip_dim(state.sh_h, trace_mip);
    upload(trace_w, trace_h, state.screen_w, state.screen_h,
           base_flags | (isfast ? kWrvShFlagIsFastNoise : 0u)
               | (sky_open_view ? kWrvShFlagSkyOpenView : 0u));
    std::array<ID3D11ShaderResourceView*, 6> faces = {state.face_srv[0], state.face_srv[1], state.face_srv[2],
                                                      state.face_srv[3], state.face_srv[4], state.face_srv[5]};
    std::array<ID3D11UnorderedAccessView*, 5> uavs = {state.sh_pyramid[0].uav[trace_mip],
                                                      state.sh_pyramid[1].uav[trace_mip],
                                                      luma_l1 ? nullptr : state.sh_pyramid[2].uav[trace_mip],
                                                      state.sh_coverage.uav[trace_mip],
                                                      sky_open_view ? state.sky_open.uav : nullptr};
    context->CSSetShaderResources(0u, 1u, &state.dn_pyramid.srv[trace_mip]);
    ID3D11ShaderResourceView* isfast_noise =
        isfast ? NativeView(temporal.isfast_noise) : nullptr;
    context->CSSetShaderResources(1u, 1u, &isfast_noise);
    // M2.8b: the resolved sky at t2 and the game's environment cube at t3, both optional.
    std::array<ID3D11ShaderResourceView*, 2> sky_srvs = {sky_on ? state.sky_resolved.srv : nullptr, inputs.env_cube};
    context->CSSetShaderResources(2u, 2u, sky_srvs.data());
    context->CSSetShaderResources(10u, 6u, faces.data());
    std::array<ID3D11SamplerState*, 2> trace_samplers = {state.face_sampler, state.linear_sampler};
    context->CSSetSamplers(0u, 2u, trace_samplers.data());
    context->CSSetShader(state.gi_sh_trace_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 5u, uavs.data(), nullptr);
    context->Dispatch(CeilDiv(trace_w, 8u), CeilDiv(trace_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 5u, kNullUavs, nullptr);
    context->CSSetSamplers(0u, 2u, kNullSamplers);
    context->CSSetShaderResources(0u, 1u, kNullSrvs);
    context->CSSetShaderResources(1u, 1u, kNullSrvs);
    context->CSSetShaderResources(2u, 2u, kNullSrvs);
    context->CSSetShaderResources(10u, 6u, kNullSrvs);
    PassEnd(context, profiler::WrvGpuRow::GI_SH_TRACE);
    if (isfast) state.isfast_noise_bound = true;
  }

  if (temporal_on) {
    const uint32_t trace_w = mip_dim(state.sh_w, trace_mip);
    const uint32_t trace_h = mip_dim(state.sh_h, trace_mip);
    const uint32_t read = state.sh_history_index;
    const uint32_t write = read ^ 1u;
    const bool history_ok = temporal_active && state.sh_history_state.valid
                            && temporal.frame == state.sh_history_state.frame + 1u
                            && state.sh_history_state.width == trace_w && state.sh_history_state.height == trace_h
                            && state.sh_history_state.luma_l1 == luma_l1;
    WrvGiShTemporalCb temporal_cb = {};
    temporal_cb.size[0] = trace_w;
    temporal_cb.size[1] = trace_h;
    temporal_cb.size[2] = state.screen_w;
    temporal_cb.size[3] = state.screen_h;
    temporal_cb.temporal[0] = std::clamp(g_gi_svgf_history, 0.f, 0.98f);
    temporal_cb.temporal[1] = std::clamp(g_gi_svgf_depth_reject, 0.f, 4.f);
    temporal_cb.temporal[2] = std::clamp(g_gi_svgf_normal_reject, -1.f, 1.f);
    temporal_cb.temporal[3] = std::clamp(g_gi_svgf_history_length, 4.f, 128.f);
    temporal_cb.state[0] = history_ok ? 1u : 0u;
    temporal_cb.state[1] = luma_l1 ? 1u : 0u;
    temporal_cb.state[2] = gi_divisor;
    temporal_cb.misc[0] = 256.f;  // dn_pyramid .r is distance / 256 m
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(state.gi_sh_temporal_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, &temporal_cb, sizeof(temporal_cb));
      context->Unmap(state.gi_sh_temporal_cb, 0u);
    }
    PassBegin(context, profiler::WrvGpuRow::GI_SH_TEMPORAL);
    BindComputeConstants(context, inputs.scene_cb);
    ID3D11Buffer* temporal_buffer = state.gi_sh_temporal_cb;
    context->CSSetConstantBuffers(10u, 1u, &temporal_buffer);
    std::array<ID3D11ShaderResourceView*, 12> history_srvs = {
        state.sh_pyramid[0].srv[trace_mip], state.sh_pyramid[1].srv[trace_mip],
        luma_l1 ? nullptr : state.sh_pyramid[2].srv[trace_mip], state.dn_pyramid.srv[trace_mip],
        NativeView(temporal.motion), state.sh_history[0][read].srv[0], state.sh_history[1][read].srv[0],
        luma_l1 ? nullptr : state.sh_history[2][read].srv[0], state.sh_history_guide[read].srv, inputs.depth,
        state.sh_coverage.srv[trace_mip], state.sh_coverage_history[read].srv[0]};
    std::array<ID3D11UnorderedAccessView*, 5> history_uavs = {
        state.sh_history[0][write].uav[0], state.sh_history[1][write].uav[0],
        luma_l1 ? nullptr : state.sh_history[2][write].uav[0], state.sh_history_guide[write].uav,
        state.sh_coverage_history[write].uav[0]};
    std::array<ID3D11SamplerState*, 2> history_samplers = {state.point_sampler, state.linear_sampler};
    context->CSSetShaderResources(0u, 12u, history_srvs.data());
    context->CSSetSamplers(0u, 2u, history_samplers.data());
    context->CSSetShader(state.gi_sh_temporal_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 5u, history_uavs.data(), nullptr);
    context->Dispatch(CeilDiv(trace_w, 8u), CeilDiv(trace_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 5u, kNullUavs, nullptr);
    context->CSSetSamplers(0u, 2u, kNullSamplers);
    context->CSSetShaderResources(0u, 12u, kNullSrvs);
    PassEnd(context, profiler::WrvGpuRow::GI_SH_TEMPORAL);
    // M2.10: the three history copies are their own row, so the temporal dispatch is not credited with them.
    PassBegin(context, profiler::WrvGpuRow::GI_SH_HISTORY_COPY);
    // The upsample and the fused evaluation read the same pyramid mips, so the temporal result replaces the trace mips.
    context->CopySubresourceRegion(state.sh_pyramid[0].texture, trace_mip, 0u, 0u, 0u,
                                   state.sh_history[0][write].texture, 0u, nullptr);
    context->CopySubresourceRegion(state.sh_pyramid[1].texture, trace_mip, 0u, 0u, 0u,
                                   state.sh_history[1][write].texture, 0u, nullptr);
    if (!luma_l1) {
      context->CopySubresourceRegion(state.sh_pyramid[2].texture, trace_mip, 0u, 0u, 0u,
                                     state.sh_history[2][write].texture, 0u, nullptr);
    }
    context->CopySubresourceRegion(state.sh_coverage.texture, trace_mip, 0u, 0u, 0u,
                                   state.sh_coverage_history[write].texture, 0u, nullptr);
    PassEnd(context, profiler::WrvGpuRow::GI_SH_HISTORY_COPY);
    state.sh_history_index = write;
    state.sh_history_state = {
        .frame = temporal.frame,
        .width = trace_w,
        .height = trace_h,
        .luma_l1 = luma_l1,
        .valid = true,
    };
    state.gi_temporal_active = temporal_active;
  }

  PassBegin(context, profiler::WrvGpuRow::GI_SH_UPSAMPLE);
  for (uint32_t mip = trace_mip; mip > 0u; --mip) {
    const uint32_t dst_w = mip_dim(state.sh_w, mip - 1u);
    const uint32_t dst_h = mip_dim(state.sh_h, mip - 1u);
    const uint32_t src_w = mip_dim(state.sh_w, mip);
    const uint32_t src_h = mip_dim(state.sh_h, mip);
    upload(dst_w, dst_h, src_w, src_h, base_flags);
    std::array<ID3D11ShaderResourceView*, 6> srvs = {
        state.dn_pyramid.srv[mip - 1u], state.dn_pyramid.srv[mip], state.sh_pyramid[0].srv[mip],
        state.sh_pyramid[1].srv[mip], luma_l1 ? nullptr : state.sh_pyramid[2].srv[mip],
        state.sh_coverage.srv[mip]};
    std::array<ID3D11UnorderedAccessView*, 4> uavs = {state.sh_pyramid[0].uav[mip - 1u],
                                                      state.sh_pyramid[1].uav[mip - 1u],
                                                      luma_l1 ? nullptr : state.sh_pyramid[2].uav[mip - 1u],
                                                      state.sh_coverage.uav[mip - 1u]};
    context->CSSetShaderResources(0u, 6u, srvs.data());
    context->CSSetUnorderedAccessViews(0u, 4u, uavs.data(), nullptr);
    context->CSSetShader(state.gi_sh_upsample_cs, nullptr, 0u);
    context->Dispatch(CeilDiv(dst_w, 8u), CeilDiv(dst_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 4u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 6u, kNullSrvs);
  }
  PassEnd(context, profiler::WrvGpuRow::GI_SH_UPSAMPLE);
  {
    // Fused 1/2 -> Full upsample plus Order-1 evaluation against the native full-resolution shading normal.
    PassBegin(context, profiler::WrvGpuRow::GI_SH_FINAL);
    const uint32_t src_w = state.sh_w;
    const uint32_t src_h = state.sh_h;
    upload(state.screen_w, state.screen_h, src_w, src_h, base_flags);
    std::array<ID3D11ShaderResourceView*, 7> srvs = {
        inputs.depth, inputs.mrt0, state.dn_pyramid.srv[0], state.sh_pyramid[0].srv[0], state.sh_pyramid[1].srv[0],
        luma_l1 ? nullptr : state.sh_pyramid[2].srv[0], state.sh_coverage.srv[0]};
    context->CSSetShaderResources(0u, 7u, srvs.data());
    context->CSSetUnorderedAccessViews(0u, 1u, &state.sh_gi_out.uav, nullptr);
    context->CSSetShader(state.gi_sh_eval_cs, nullptr, 0u);
    context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 7u, kNullSrvs);
    PassEnd(context, profiler::WrvGpuRow::GI_SH_FINAL);
  }
}

// Runs the slim AO chain for one lighting draw and returns the SRV the lighting shader should see at t53: the temporal
// history directly when AO traces at Full resolution with no spatial filter, the last a-trous target otherwise, or the
// full-resolution upsample when AO traces at 1/2. One timing window covers temporal, filter and upsample.
inline ID3D11ShaderResourceView* RunAoChain(ID3D11DeviceContext* context, const WrvLightingInputs& inputs,
                                            const WrvTemporalInputs& temporal, bool motion_ok, uint32_t divisor,
                                            uint32_t iterations) {
  WrvBackendState& state = g_backend;
  if (state.ao_denoise_cs == nullptr || state.ao_filter_cs == nullptr || state.ao_upsample_cs == nullptr
      || state.ao_history[0].texture == nullptr || state.ao_denoise_cb == nullptr) {
    return nullptr;
  }
  const uint32_t read = state.ao_history_index;
  const uint32_t write = read ^ 1u;
  const bool history_ok = motion_ok && state.ao_history_state.valid && temporal.frame == state.ao_history_state.frame + 1u
                          && state.ao_history_state.width == state.ao_w && state.ao_history_state.height == state.ao_h;
  WrvAoDenoiseCb cb = {};
  cb.size[0] = state.ao_w;
  cb.size[1] = state.ao_h;
  cb.size[2] = state.screen_w;
  cb.size[3] = state.screen_h;
  cb.temporal[0] = std::clamp(g_ao_svgf_history, 0.f, 0.98f);
  cb.temporal[1] = std::clamp(g_ao_denoise_depth_reject, 0.f, 4.f);
  cb.temporal[2] = std::clamp(g_ao_denoise_normal_reject, -1.f, 1.f);
  cb.temporal[3] = std::clamp(g_ao_denoise_history_length, 4.f, 128.f);
  cb.spatial[0] = std::clamp(g_ao_denoise_depth_sigma, 0.05f, 32.f);
  cb.spatial[1] = std::clamp(g_ao_denoise_normal_power, 0.f, 256.f);
  cb.spatial[2] = 1.f;
  cb.spatial[3] = static_cast<float>(iterations);
  cb.state[0] = history_ok ? 1u : 0u;
  cb.state[1] = divisor;
  cb.state[2] = internal::g_render.depth_inverted ? 1u : 0u;
  cb.state[3] = 1u;
  const auto upload = [context, &cb](const float filter_step) {
    WrvAoDenoiseCb staged = cb;
    staged.spatial[2] = filter_step;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(context->Map(g_backend.ao_denoise_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, &staged, sizeof(staged));
      context->Unmap(g_backend.ao_denoise_cb, 0u);
    }
  };

  BindComputeConstants(context, inputs.scene_cb);
  ID3D11Buffer* ao_cb = state.ao_denoise_cb;
  context->CSSetConstantBuffers(10u, 1u, &ao_cb);
  std::array<ID3D11SamplerState*, 2> samplers = {state.point_sampler, state.linear_sampler};
  context->CSSetSamplers(0u, 2u, samplers.data());
  const uint32_t groups_x = CeilDiv(state.ao_w, 8u);
  const uint32_t groups_y = CeilDiv(state.ao_h, 8u);

  // Temporal: raw AO -> history[write], normal history alongside.
  upload(1.f);
  std::array<ID3D11ShaderResourceView*, 6> temporal_srvs = {
      state.raw_ao_srv, inputs.depth, inputs.mrt0, NativeView(temporal.motion),
      state.ao_history[read].srv, state.ao_normal[read].srv};
  std::array<ID3D11UnorderedAccessView*, 2> temporal_uavs = {state.ao_history[write].uav,
                                                             state.ao_normal[write].uav};
  context->CSSetShaderResources(0u, 6u, temporal_srvs.data());
  context->CSSetUnorderedAccessViews(0u, 2u, temporal_uavs.data(), nullptr);
  context->CSSetShader(state.ao_denoise_cs, nullptr, 0u);
  PassBegin(context, profiler::WrvGpuRow::AO_TEMPORAL);
  context->Dispatch(groups_x, groups_y, 1u);
  PassEnd(context, profiler::WrvGpuRow::AO_TEMPORAL);
  context->CSSetUnorderedAccessViews(0u, 2u, kNullUavs, nullptr);
  context->CSSetShaderResources(0u, 6u, kNullSrvs);
  state.ao_history_index = write;
  state.ao_history_state = {.frame = temporal.frame, .width = state.ao_w, .height = state.ao_h, .valid = true};

  ID3D11ShaderResourceView* final_view = state.ao_history[write].srv;
  for (uint32_t iteration = 0u; iteration < iterations; ++iteration) {
    upload(static_cast<float>(1u << iteration));
    std::array<ID3D11ShaderResourceView*, 3> filter_srvs = {final_view, state.ao_history[write].srv,
                                                            state.ao_normal[write].srv};
    ID3D11UnorderedAccessView* filter_uav = state.ao_ping[iteration & 1u].uav;
    context->CSSetShaderResources(0u, 3u, filter_srvs.data());
    context->CSSetUnorderedAccessViews(0u, 1u, &filter_uav, nullptr);
    context->CSSetShader(state.ao_filter_cs, nullptr, 0u);
    PassBegin(context, profiler::WrvGpuRow::AO_SPATIAL);
    context->Dispatch(groups_x, groups_y, 1u);
    PassEnd(context, profiler::WrvGpuRow::AO_SPATIAL);
    context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 3u, kNullSrvs);
    final_view = state.ao_ping[iteration & 1u].srv;
  }

  if (divisor == 2u && state.ao_output.srv != nullptr) {
    upload(1.f);
    std::array<ID3D11ShaderResourceView*, 5> upsample_srvs = {inputs.depth, inputs.mrt0, final_view,
                                                              state.ao_history[write].srv,
                                                              state.ao_normal[write].srv};
    context->CSSetShaderResources(0u, 5u, upsample_srvs.data());
    context->CSSetUnorderedAccessViews(0u, 1u, &state.ao_output.uav, nullptr);
    context->CSSetShader(state.ao_upsample_cs, nullptr, 0u);
    PassBegin(context, profiler::WrvGpuRow::AO_UPSAMPLE);
    context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
    PassEnd(context, profiler::WrvGpuRow::AO_UPSAMPLE);
    context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 5u, kNullSrvs);
    final_view = state.ao_output.srv;
  }
  context->CSSetSamplers(0u, 2u, kNullSamplers);
  return final_view;
}

// Fills the settings-derived b10 rows shared by the lighting reflection chain and the M3.4 water trace. Frame state (dims,
// history validity, SSR availability, denoiser mode, the previous variance mask) stays with each caller.
inline void FillReflectionSettings(WrvReflectionCb& cb) {
  cb.miss[0] = static_cast<float>(std::clamp<int>(static_cast<int>(std::lround(g_refl_miss_fallback)), 0, 3));
  cb.miss[1] = std::clamp(g_refl_miss_strength, 0.f, 2.f);
  cb.denoise[0] = std::clamp(g_refl_temporal_strength, 0.f, 0.99f);
  cb.denoise[1] = std::clamp(g_refl_temporal_clamp, 0.5f, 3.f);
  cb.denoise[2] = std::clamp(g_refl_mirror_sharpness, 0.f, 1.f);
  cb.roughness[0] = std::clamp(g_refl_roughness_scale, 0.f, 3.f);
  cb.roughness[1] = std::clamp(g_refl_roughness_curve, 0.25f, 4.f);
  cb.roughness[2] = std::clamp(g_refl_mirror_threshold, 0.f, 0.3f);
  cb.trace[0] = std::lround(g_refl_ssr_occluded_hits) >= 1 ? 1.f : 0.f;
  cb.trace[1] = static_cast<float>(
      std::clamp<int>(static_cast<int>(std::lround(g_refl_water_occluded_fill)), 0, 2));
  cb.trace[2] = std::clamp(g_refl_water_intensity, 0.f, 2.f);
  cb.trace[3] = static_cast<float>(std::clamp<int>(static_cast<int>(std::lround(g_refl_water_roughness)), 0, 2));
  cb.apply[0] = g_refl_apply_surfaces >= 0.5f ? 1.f : 0.f;
  cb.apply[1] = g_refl_apply_crystal >= 0.5f ? 1.f : 0.f;
  cb.apply[2] = g_refl_apply_planar >= 0.5f ? 1.f : 0.f;
  cb.apply[3] = std::clamp(g_refl_water_confidence, 0.f, 1.f);
  cb.fallback[0] = std::clamp(g_refl_fallback_start, 0.f, 1.f);
  cb.fallback[1] = std::clamp(g_refl_fallback_width, 0.01f, 0.5f);
  cb.fallback[2] = std::clamp(g_refl_water_roughness_value, 0.f, 0.3f);
  cb.fallback[3] = std::clamp(g_refl_water_temporal, 0.f, 0.95f);
  cb.ssr[1] =
      static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_refl_ssr_colour_source)), 0, 1));
  cb.ssr[2] = 1u
      << static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_refl_ssr_rays_per_quad)), 0, 2));
  cb.ssr[3] =
      static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_refl_ssr_most_detailed_mip)), 0, 4));
  cb.ssr_fade[0] = std::clamp(g_refl_ssr_roughness_cutoff, 0.f, 1.f);
  cb.ssr_fade[1] = std::clamp(g_refl_ssr_roughness_fade, 0.f, 1.f);
  cb.ssr_fade[2] = std::clamp(g_refl_ssr_grazing_start, 0.f, 1.f);
  cb.ssr_fade[3] = std::clamp(g_refl_ssr_grazing_end, 0.f, 1.f);
  cb.ssr_hit[0] = std::clamp(g_refl_ssr_edge_fade, 0.f, 0.5f);
  cb.ssr_hit[1] = std::clamp(g_refl_ssr_confidence_strength, 0.f, 2.f);
  cb.ssr_hit[2] = std::clamp(g_refl_ssr_depth_thickness, 0.01f, 2.f);
  cb.ssr_hit[3] = std::clamp(g_refl_ssr_max_ray_length, 1.f, 5000.f);
  cb.ssr_flags[0] =
      static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_refl_ssr_max_intersections)), 8, 256));
  // M3.10 SSR Ray: Mirror (0) traces the exact reflection, Random (1) samples the roughness lobe. It is the only
  // settings-derived bit FillReflectionSettings writes into ssr_flags.z, so both callers OR their frame and water bits
  // onto it.
  cb.ssr_flags[2] = std::lround(g_refl_ssr_ray_mode) >= 1 ? 8u : 0u;
  cb.denoiser[1] = static_cast<float>(std::clamp<int>(static_cast<int>(std::lround(g_refl_spatial_radius)), 0, 3));
  cb.denoiser[2] = g_refl_hit_reprojection >= 0.5f ? 1.f : 0.f;
  cb.denoiser[3] = std::clamp(g_refl_ssr_roughness_blur, 0.f, 2.f);
  cb.variance[0] = std::clamp(g_refl_ssr_variance_threshold, 0.f, 0.05f);
  cb.variance[1] = g_refl_ssr_variance_guided >= 0.5f ? 1.f : 0.f;
  cb.cache[0] = g_refl_cache >= 0.5f ? 1.f : 0.f;
  cb.cache[1] = std::clamp(g_refl_cache_strength, 0.f, 1.f);
  cb.cache[2] = std::clamp(g_refl_cache_tolerance, 0.25f, 4.f);
}

// M3.24h: clamp the Probe Height setting. 0 disables the height anchor and keeps the probe at camera height.
inline float ReflectionProbeHeight() {
  return std::clamp(std::isfinite(g_refl_probe_height) ? g_refl_probe_height : 1.f, 0.f, 4.f);
}

// M3.24h: one 32x18 group samples the reflecting floor for the surface or water input and writes its slot of the floor
// buffer. The mode, slot, profile, depth polarity and camera travel in b12 WrvPass (state.x/y, flags.y/z, ao_params.xyz),
// so the shader needs no constant buffer of its own. M3.24i drops the surface guide test; the guide SRV stays bound at t0
// for the shared binding layout and is unused.
inline void DispatchProbeFloor(ID3D11DeviceContext* context, uint32_t mode, uint32_t slot,
                               ID3D11ShaderResourceView* guide, ID3D11ShaderResourceView* depth,
                               ID3D11ShaderResourceView* mrt0, const float camera_pos[3]) {
  WrvBackendState& state = g_backend;
  if (context == nullptr || state.probe_floor_cs == nullptr || state.probe_floor_uav == nullptr || depth == nullptr
      || mrt0 == nullptr) {
    return;
  }
  WrvPassCb pass = {};
  pass.state[0] = mode;
  pass.state[1] = slot;
  pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  pass.flags[2] = static_cast<uint32_t>(g_game_profile) - 1u;
  for (uint32_t axis = 0u; axis < 3u; ++axis) pass.ao_params[axis] = camera_pos[axis];
  UploadPassConstants(context, pass);
  std::array<ID3D11ShaderResourceView*, 3> srvs = {guide, depth, mrt0};
  context->CSSetShaderResources(0u, 3u, srvs.data());
  context->CSSetShader(state.probe_floor_cs, nullptr, 0u);
  context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_floor_uav, nullptr);
  PassBegin(context, profiler::WrvGpuRow::REFL_PROBE_FLOOR);
  context->Dispatch(1u, 1u, 1u);
  PassEnd(context, profiler::WrvGpuRow::REFL_PROBE_FLOOR);
  context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
  context->CSSetShaderResources(0u, 3u, kNullSrvs);
}

// M3.1 reflections: guide -> trace -> resolve. Returns the full-resolution history colour the lighting shaders read at
// t52, or null when nothing could run. The chain is created by the caller on the same draw.
inline ID3D11ShaderResourceView* RunReflectionPasses(ID3D11DeviceContext* context, const WrvLightingInputs& inputs,
                                                     const WrvTemporalInputs& temporal, bool motion_ok,
                                                     uint32_t divisor) {
  WrvBackendState& state = g_backend;
  if (state.refl_guide_cs == nullptr || state.refl_trace_cs == nullptr || state.refl_resolve_cs == nullptr
      || state.reflection_cb == nullptr || state.refl_guide_tex == nullptr || state.refl_trace_tex == nullptr
      || state.refl_history[0].texture == nullptr) {
    return nullptr;
  }

  // M3.13: the world cache is owned by the reflection chain; turning it off releases its footprint immediately.
  if (g_refl_cache < 0.5f) ReleaseReflectionCache(state);

  // M3.17: the per-pixel cache debug target exists only while its view is selected, so normal play never pays for it.
  const bool view_refl_cache = RequestedDebugView() == static_cast<uint32_t>(WrvDebugView::REFLECTION_CACHE);
  if (!view_refl_cache) {
    ReleaseReflectionCacheDebug(state);
  } else if (state.refl_cache_debug.texture == nullptr && state.refl_w != 0u && state.refl_h != 0u) {
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    const bool created = device != nullptr
        && CreateWrvScreenTexture(device, state.refl_w, state.refl_h, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                  state.refl_cache_debug);
    if (device != nullptr) device->Release();
    if (created) {
      const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
      context->ClearUnorderedAccessViewFloat(state.refl_cache_debug.uav, zero);
      state.refl_cache_debug_bytes = static_cast<uint64_t>(state.refl_w) * state.refl_h * 8u;
      state.refl_bytes += state.refl_cache_debug_bytes;
      state.vram_bytes += state.refl_cache_debug_bytes;
    }
  }

  // The bound environment cube supplies the Falcom-matched angle's face size and mip count and its own miss fallback; a
  // missing cube disables that fallback but the probe trace still runs. M3.7 also keeps a referenced copy so a later water
  // SSR draw can use it as water's last miss fallback.
  state.refl_env_face = 0u;
  state.refl_env_levels = 0u;
  if (inputs.env_cube != state.refl_env_cube_srv) {
    if (inputs.env_cube != nullptr) inputs.env_cube->AddRef();
    if (state.refl_env_cube_srv != nullptr) state.refl_env_cube_srv->Release();
    state.refl_env_cube_srv = inputs.env_cube;
  }
  if (inputs.env_cube != nullptr) {
    ID3D11Resource* resource = nullptr;
    inputs.env_cube->GetResource(&resource);
    if (resource != nullptr) {
      D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      resource->GetType(&dimension);
      if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC desc = {};
        static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
        state.refl_env_face = desc.Width;
        state.refl_env_levels = desc.MipLevels;
      }
      resource->Release();
    }
  }

  const uint32_t read = state.refl_history_index;
  const uint32_t write = read ^ 1u;
  const bool history_ok = motion_ok && state.refl_history_state.valid
      && temporal.frame == state.refl_history_state.frame + 1u
      && state.refl_history_state.width == state.screen_w
      && state.refl_history_state.height == state.screen_h;

  // M3.3 denoiser selection. DNSR falls back to Simple when its chain could not be created; Off skips all filtering.
  const bool classify_ready = state.ssr_classify_cs != nullptr && state.ssr_ray_list_uav != nullptr
      && state.ssr_counter_uav != nullptr;
  const uint32_t requested_denoiser =
      static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_refl_denoiser)), 0, 2));
  const uint32_t effective_mode = (requested_denoiser == 1u && state.dnsr_ready && classify_ready)
      ? 1u
      : (requested_denoiser == 2u ? 2u : 0u);
  if (state.refl_denoiser_mode != effective_mode) {
    state.refl_history_state = {};
    state.dnsr_history_state = {};
    state.refl_denoiser_mode = effective_mode;
  }

  // The previous scene-constant copy already lives on the GPU, so hit-distance reprojection is valid whenever that copy
  // was taken on the frame the DNSR history belongs to and is large enough to hold the c16 view-projection.
  const uint32_t prev_scene_cb_slot = state.sky_scene_cb_index ^ 1u;
  const bool prev_view_proj_valid = state.sky_scene_cb[prev_scene_cb_slot] != nullptr
      && state.sky_scene_cb_frame[prev_scene_cb_slot] != std::numeric_limits<uint64_t>::max()
      && state.sky_scene_cb_frame[prev_scene_cb_slot] + 1u == state.frame_index
      && state.sky_scene_cb_bytes
          >= falcom_world::contract::kSceneViewProjOffset + falcom_world::contract::kSceneViewProjBytes;
  const bool hit_reprojection = g_refl_hit_reprojection >= 0.5f && prev_view_proj_valid;
  const bool dnsr_state_valid = state.dnsr_history_state.valid
      && temporal.frame == state.dnsr_history_state.frame + 1u
      && state.dnsr_history_state.width == state.refl_w
      && state.dnsr_history_state.height == state.refl_h;
  const bool dnsr_history_ok = dnsr_state_valid && (hit_reprojection || motion_ok);
  const bool variance_valid = dnsr_state_valid;
  const bool variance_guided = effective_mode == 1u && g_refl_ssr_variance_guided >= 0.5f;
  const bool dnsr_requested = effective_mode == 1u && state.dnsr_ready;

  // M3.2: the screen-space trace needs its own passes, the depth pyramid and a colour source. The previous-frame source
  // is only usable while the scene copy belongs to the frame that precedes this one.
  const uint32_t colour_source =
      static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_refl_ssr_colour_source)), 0, 1));
  const bool scene_valid =
      state.scene_color_srv != nullptr && state.scene_color_copied_frame + 1u == state.frame_index;
  const bool radiance_valid = state.radiance_srv != nullptr;
  const bool ray_count_pending = state.ssr_counter_pending;
  if (ray_count_pending) {
    D3D11_MAPPED_SUBRESOURCE staging = {};
    if (SUCCEEDED(context->Map(state.ssr_counter_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &staging))) {
      state.ssr_ray_count = static_cast<const uint32_t*>(staging.pData)[1];
      state.ssr_counter_pending = false;
      context->Unmap(state.ssr_counter_staging, 0u);
    }
  }
  const bool ssr_ready = g_refl_ssr >= 0.5f
      && state.hiz_levels > 0u && state.hiz_cs != nullptr && state.hiz_srv != nullptr
      && state.ssr_classify_cs != nullptr && state.ssr_args_cs != nullptr && state.ssr_intersect_cs != nullptr
      && state.ssr_result.texture != nullptr && state.ssr_distance.texture != nullptr
      && state.ssr_ray_list_srv != nullptr && state.ssr_ray_list_uav != nullptr && state.ssr_counter_srv != nullptr
      && state.ssr_counter_uav != nullptr && state.ssr_args_uav != nullptr
      && (colour_source == 0u ? (scene_valid && motion_ok) : radiance_valid);

  // M3.21: the set the write pass last filled is this frame's read set. The write happens at the tonemap, after this draw.
  const bool cache_bound = g_refl_cache >= 0.5f && state.refl_cache_srv != nullptr;

  WrvReflectionCb cb = {};
  cb.dims[0] = state.refl_w;
  cb.dims[1] = state.refl_h;
  cb.dims[2] = state.screen_w;
  cb.dims[3] = state.screen_h;
  cb.flags[0] = static_cast<uint32_t>(g_game_profile) - 1u;
  cb.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  cb.flags[2] = std::max(divisor, 1u);
  cb.flags[3] = ((effective_mode == 0u ? history_ok : (effective_mode == 1u ? dnsr_history_ok : false)) ? 1u : 0u);
  FillReflectionSettings(cb);
  // M3.24d: a probe swap replaces the front cube in one frame, so the DNSR temporal pass dissolves the probe-traced
  // history over kProbeSwapFadeFrames instead of letting its neighbourhood clamp cut it off. The Simple denoiser and the
  // history-less water trace read 0.
  cb.denoise[3] = 0.f;
  if (g_refl_probe >= 0.5f && state.probe_front_valid && state.frame_index >= state.probe_swap_frame) {
    const uint64_t frames_since_swap = std::min(state.frame_index - state.probe_swap_frame, kProbeSwapFadeFrames);
    cb.denoise[3] = 1.f - static_cast<float>(frames_since_swap) / static_cast<float>(kProbeSwapFadeFrames);
  }
  cb.miss[2] = static_cast<float>(state.refl_env_face);
  cb.miss[3] = static_cast<float>(state.refl_env_levels);
  cb.ssr[0] = ssr_ready ? 1u : 0u;
  cb.ssr_flags[1] = state.hiz_levels;
  // bits 0..7 are the colour-source flags (bit 0 previous-frame valid, bit 1 IS-FAST, bit 2 current frame, bit 3 SSR Ray
  // Random pre-set by FillReflectionSettings), bits 8..31 the frame index the VNDF noise rotates with.
  cb.ssr_flags[2] |= ((static_cast<uint32_t>(temporal.frame) & 0xFFFFFFu) << 8u)
      | (colour_source == 0u ? (scene_valid ? 1u : 0u) : 4u)
      | (temporal.isfast_noise.handle != 0u ? 2u : 0u);
  cb.ssr_flags[3] = 0u;
  cb.denoiser[0] = static_cast<float>(effective_mode);
  cb.denoiser[2] = hit_reprojection ? 1.f : 0.f;
  cb.variance[1] = variance_guided ? 1.f : 0.f;
  cb.variance[2] = variance_valid ? 1.f : 0.f;
  cb.variance[3] = motion_ok ? 1.f : 0.f;
  cb.cache[0] = cache_bound ? 1.f : 0.f;
  cb.world_cache[0] = cache_bound ? state.refl_cache_entries : 0u;
  cb.world_cache[1] = static_cast<uint32_t>(state.frame_index);
  state.last_scene_refl_cb = cb;
  state.last_scene_refl_cb_valid = true;
  const auto upload_reflection_cb = [&cb, context, &state](uint32_t hiz_stage) {
    cb.ssr_flags[3] = hiz_stage;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(context->Map(state.reflection_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) return false;
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(state.reflection_cb, 0u);
    return true;
  };
  if (!upload_reflection_cb(0u)) return nullptr;

  BindComputeConstants(context, inputs.scene_cb);
  ID3D11Buffer* reflection_cb = state.reflection_cb;
  context->CSSetConstantBuffers(10u, 1u, &reflection_cb);

  // Guide: full resolution, material decode only.
  {
    std::array<ID3D11ShaderResourceView*, 5> srvs = {inputs.mrt0, inputs.mrt1, inputs.mrt2, inputs.depth,
                                                     inputs.deferred};
    context->CSSetShaderResources(0u, 5u, srvs.data());
    context->CSSetShader(state.refl_guide_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 1u, &state.refl_guide_uav, nullptr);
    PassBegin(context, profiler::WrvGpuRow::REFL_GUIDE);
    context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
    PassEnd(context, profiler::WrvGpuRow::REFL_GUIDE);
    context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 5u, kNullSrvs);
  }

  // M3.2 screen-space trace: depth pyramid, ray classification, indirect arguments, ray march. The intersect pass reads
  // the depth pyramid mips the two hi-z dispatches just wrote, so D3D11 orders them; the composite happens in the trace.
  if (ssr_ready) {
    std::array<ID3D11UnorderedAccessView*, 6> lower_uavs = {state.hiz.uav[0], state.hiz.uav[1], state.hiz.uav[2],
                                                            state.hiz.uav[3], state.hiz.uav[4], state.hiz.uav[5]};
    // Stage 0: the full-resolution depth into levels 0..5, one 32x32 source tile per group. The pyramid is padded, so the
    // dispatch and every level extent come from the padded size while the depth reads stop at the real screen.
    const uint32_t hiz_w = CeilDiv(state.screen_w, 512u) * 512u;
    const uint32_t hiz_h = CeilDiv(state.screen_h, 512u) * 512u;
    {
      context->CSSetShaderResources(0u, 1u, &inputs.depth);
      context->CSSetShader(state.hiz_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 6u, lower_uavs.data(), nullptr);
      PassBegin(context, profiler::WrvGpuRow::HIZ);
      context->Dispatch(CeilDiv(hiz_w, 32u), CeilDiv(hiz_h, 32u), 1u);
      PassEnd(context, profiler::WrvGpuRow::HIZ);
      context->CSSetUnorderedAccessViews(0u, 6u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 1u, kNullSrvs);
    }
    // Stage 1: level 5 into levels 6..9, one 32x32 level-5 tile per group.
    if (upload_reflection_cb(1u) && state.hiz_mip_srv[5] != nullptr) {
      std::array<ID3D11UnorderedAccessView*, 6> upper_uavs = {state.hiz.uav[6], state.hiz.uav[7], state.hiz.uav[8],
                                                              state.hiz.uav[9], nullptr, nullptr};
      const uint32_t level5_w = std::max(1u, hiz_w >> 5u);
      const uint32_t level5_h = std::max(1u, hiz_h >> 5u);
      context->CSSetShaderResources(0u, 1u, &state.hiz_mip_srv[5]);
      context->CSSetShader(state.hiz_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 6u, upper_uavs.data(), nullptr);
      PassBegin(context, profiler::WrvGpuRow::HIZ);
      context->Dispatch(CeilDiv(level5_w, 32u), CeilDiv(level5_h, 32u), 1u);
      PassEnd(context, profiler::WrvGpuRow::HIZ);
      context->CSSetUnorderedAccessViews(0u, 6u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 1u, kNullSrvs);
    }
  }

  // Classify also runs for the DNSR tile mask when the screen-space march is off; its ray list is then unused.
  if (ssr_ready || dnsr_requested) {
    const float clear[4] = {0.f, 0.f, 0.f, 0.f};
    context->ClearUnorderedAccessViewFloat(state.ssr_result.uav, clear);
    context->ClearUnorderedAccessViewFloat(state.ssr_distance.uav, clear);
    uint32_t zero_counter[2] = {0u, 0u};
    context->UpdateSubresource(state.ssr_counter, 0u, nullptr, zero_counter, 0u, 0u);
    std::array<ID3D11ShaderResourceView*, 2> classify_srvs = {
        state.refl_guide_srv, variance_guided ? state.dnsr_variance_srv[state.dnsr_history_index] : nullptr};
    context->CSSetShaderResources(0u, 2u, classify_srvs.data());
    context->CSSetShader(state.ssr_classify_cs, nullptr, 0u);
    std::array<ID3D11UnorderedAccessView*, 3> classify_uavs = {
        state.ssr_ray_list_uav, state.ssr_counter_uav, state.dnsr_tile_mask_uav};
    context->CSSetUnorderedAccessViews(0u, 3u, classify_uavs.data(), nullptr);
    PassBegin(context, profiler::WrvGpuRow::SSSR_CLASSIFY);
    context->Dispatch(CeilDiv(state.refl_w, 8u), CeilDiv(state.refl_h, 8u), 1u);
    PassEnd(context, profiler::WrvGpuRow::SSSR_CLASSIFY);
    context->CSSetUnorderedAccessViews(0u, 3u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 2u, kNullSrvs);
  }

  if (ssr_ready) {
    // Indirect arguments, then the march. `ssr_args` is D3D11_DRAW_INDIRECT_ARGS: groups x 1 x 1 x 0.
    {
      context->CSSetShader(state.ssr_args_cs, nullptr, 0u);
      std::array<ID3D11UnorderedAccessView*, 2> args_uavs = {state.ssr_counter_uav, state.ssr_args_uav};
      context->CSSetUnorderedAccessViews(0u, 2u, args_uavs.data(), nullptr);
      context->Dispatch(1u, 1u, 1u);
      context->CSSetUnorderedAccessViews(0u, 2u, kNullUavs, nullptr);
    }
    {
      ID3D11ShaderResourceView* colour =
          colour_source == 0u ? state.scene_color_srv : state.radiance_srv;
      std::array<ID3D11ShaderResourceView*, 9> srvs = {
          colour, state.hiz_srv, inputs.mrt0, state.refl_guide_srv, state.ssr_ray_list_srv,
          NativeView(temporal.motion), inputs.depth, NativeView(temporal.isfast_noise), state.ssr_counter_srv};
      std::array<ID3D11UnorderedAccessView*, 2> hit_uavs = {state.ssr_result.uav, state.ssr_distance.uav};
      std::array<ID3D11SamplerState*, 2> samplers = {state.point_sampler, state.linear_sampler};
      context->CSSetShaderResources(0u, 9u, srvs.data());
      context->CSSetSamplers(0u, 2u, samplers.data());
      context->CSSetShader(state.ssr_intersect_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 2u, hit_uavs.data(), nullptr);
      PassBegin(context, profiler::WrvGpuRow::SSSR_INTERSECT);
      context->DispatchIndirect(state.ssr_args, 0u);
      PassEnd(context, profiler::WrvGpuRow::SSSR_INTERSECT);
      context->CSSetUnorderedAccessViews(0u, 2u, kNullUavs, nullptr);
      context->CSSetSamplers(0u, 2u, kNullSamplers);
      context->CSSetShaderResources(0u, 9u, kNullSrvs);
      // Poll the ray count on a later frame; the copy must not read a bound UAV.
      context->CopyResource(state.ssr_counter_staging, state.ssr_counter);
      state.ssr_counter_pending = true;
    }
  } else {
    state.ssr_ray_count = 0u;
  }

  // Probe trace: trace resolution. t3 is the remembered sky (optional), t4 the environment cube (optional), t5 the M3.23b
  // front probe colour (optional), t6/t7 the screen-space hit pair this pass composites over, t8 the world-cache entries,
  // t9 the M3.23 front probe the probe trace marches (optional). b9 carries that probe's constants; a null buffer reads
  // zero, which selects "unavailable" and sends the texel to the miss fallback.
  {
    std::array<ID3D11ShaderResourceView*, 10> srvs = {
        state.refl_guide_srv, inputs.depth, inputs.mrt0, state.sky_resolved.srv, inputs.env_cube,
        state.probe_colour_srv[0], ssr_ready ? state.ssr_result.srv : nullptr,
        ssr_ready ? state.ssr_distance.srv : nullptr, cache_bound ? state.refl_cache_srv : nullptr,
        state.probe_srv[0]};
    std::array<ID3D11UnorderedAccessView*, 4> uavs = {state.refl_trace_uav, state.refl_trace_distance_uav,
                                                      state.refl_source.uav, state.refl_cache_debug.uav};
    std::array<ID3D11SamplerState*, 3> samplers = {nullptr, state.linear_sampler, state.point_sampler};
    std::array<ID3D11Buffer*, 1> probe_cb = {state.probe_cb};
    context->CSSetConstantBuffers(9u, 1u, probe_cb.data());
    context->CSSetShaderResources(0u, 10u, srvs.data());
    context->CSSetSamplers(0u, 3u, samplers.data());
    context->CSSetShader(state.refl_trace_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 4u, uavs.data(), nullptr);
    PassBegin(context, profiler::WrvGpuRow::REFL_TRACE);
    context->Dispatch(CeilDiv(state.refl_w, 8u), CeilDiv(state.refl_h, 8u), 1u);
    PassEnd(context, profiler::WrvGpuRow::REFL_TRACE);
    context->CSSetUnorderedAccessViews(0u, 4u, kNullUavs, nullptr);
    context->CSSetSamplers(0u, 3u, kNullSamplers);
    context->CSSetConstantBuffers(9u, 1u, kNullCbs);
    context->CSSetShaderResources(0u, 10u, kNullSrvs);
  }

  // M3.24g probe thick-hit hole fill: a thick hit means the probe cannot see that space, so its Miss Fallback is unrelated
  // to the pixels around it and shows as a patch with a hard edge. The seed writes each trace texel's contributor weight
  // (covered and not from a thick hit) with its premultiplied colour into level 0, the mip pass box-averages that pair, and
  // the apply pass blends each hole toward the finest level that carries coverage around it. It runs before every denoiser,
  // so the fill is filtered like the rest of the trace, and the hit flag, distance and debug source stay untouched.
  if (state.refl_fill.texture != nullptr && state.refl_fill_srv != nullptr && state.refl_fill_seed_cs != nullptr
      && state.refl_fill_mips_cs != nullptr && state.refl_fill_apply_cs != nullptr && g_refl_probe >= 0.5f
      && g_refl_probe_hole_fill >= 0.5f) {
    const uint32_t fill_groups_x = CeilDiv(state.refl_w, 8u);
    const uint32_t fill_groups_y = CeilDiv(state.refl_h, 8u);
    PassBegin(context, profiler::WrvGpuRow::REFL_HOLE_FILL);
    {
      std::array<ID3D11ShaderResourceView*, 4> srvs = {state.refl_guide_srv, inputs.depth, state.refl_trace_srv,
                                                       state.refl_source.srv};
      context->CSSetShaderResources(0u, 4u, srvs.data());
      context->CSSetShader(state.refl_fill_seed_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.refl_fill.uav[0], nullptr);
      context->Dispatch(fill_groups_x, fill_groups_y, 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 4u, kNullSrvs);
    }
    context->CSSetShader(state.refl_fill_mips_cs, nullptr, 0u);
    for (uint32_t mip = 1u; mip < state.refl_fill_levels; ++mip) {
      ID3D11ShaderResourceView* source = state.refl_fill.srv[mip - 1u];
      ID3D11UnorderedAccessView* target = state.refl_fill.uav[mip];
      const uint32_t mip_w = std::max(state.refl_w >> mip, 1u);
      const uint32_t mip_h = std::max(state.refl_h >> mip, 1u);
      context->CSSetShaderResources(0u, 1u, &source);
      context->CSSetUnorderedAccessViews(0u, 1u, &target, nullptr);
      context->Dispatch(CeilDiv(mip_w, 8u), CeilDiv(mip_h, 8u), 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 1u, kNullSrvs);
    }
    {
      std::array<ID3D11ShaderResourceView*, 2> srvs = {state.refl_fill_srv, state.refl_source.srv};
      ID3D11SamplerState* linear_sampler = state.linear_sampler;
      context->CSSetShaderResources(0u, 2u, srvs.data());
      context->CSSetSamplers(1u, 1u, &linear_sampler);
      context->CSSetShader(state.refl_fill_apply_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.refl_trace_uav, nullptr);
      context->Dispatch(fill_groups_x, fill_groups_y, 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetSamplers(1u, 1u, kNullSamplers);
      context->CSSetShaderResources(0u, 2u, kNullSrvs);
    }
    PassEnd(context, profiler::WrvGpuRow::REFL_HOLE_FILL);
  }

  // M3.24h reflecting-floor height probe, surface input: samples depth and mrt0 at a 32x18 grid so the next frame can
  // anchor the reflection probe near the floor the low reflection rays leave from.
  if (g_refl_probe >= 0.5f && ReflectionProbeHeight() > 0.f && state.probe_floor_cs != nullptr
      && state.probe_floor_uav != nullptr && state.probe_floor_staging != nullptr) {
    DispatchProbeFloor(context, 0u, 0u, state.refl_guide_srv, inputs.depth, inputs.mrt0,
                       internal::g_render.camera_pos);
  }

  // M3.3 AMD reflection denoiser: spatial -> temporal -> optional blur, all at trace resolution where AMD runs them.
  // The resolve then only upsamples; Simple keeps the M3.1 post-upsample temporal filter. M3.10: the temporal pass writes
  // the history write slot itself (AMD's layout), so that raw result is what the next frame's temporal pass reads, and the
  // blur consumes it from the same slot instead of a separate target.
  ID3D11ShaderResourceView* trace_result = state.refl_trace_srv;
  const bool dnsr_active = effective_mode == 1u && state.dnsr_ready;
  const uint32_t dnsr_read = state.dnsr_history_index;
  const uint32_t dnsr_write = dnsr_read ^ 1u;
  const bool blur_pass = g_refl_blur_pass >= 0.5f;
  if (dnsr_active) {
    const uint32_t trace_groups_x = CeilDiv(state.refl_w, 8u);
    const uint32_t trace_groups_y = CeilDiv(state.refl_h, 8u);
    {
      std::array<ID3D11ShaderResourceView*, 5> srvs = {state.refl_trace_srv, state.refl_guide_srv, inputs.depth,
                                                       inputs.mrt0, state.dnsr_tile_mask_srv};
      context->CSSetShaderResources(0u, 5u, srvs.data());
      context->CSSetShader(state.dnsr_spatial_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.dnsr_spatial.uav, nullptr);
      PassBegin(context, profiler::WrvGpuRow::DNSR_SPATIAL);
      context->Dispatch(trace_groups_x, trace_groups_y, 1u);
      PassEnd(context, profiler::WrvGpuRow::DNSR_SPATIAL);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 5u, kNullSrvs);
    }
    {
      std::array<ID3D11ShaderResourceView*, 10> srvs = {
          state.dnsr_spatial.srv, state.refl_guide_srv, inputs.depth, inputs.mrt0, state.refl_trace_distance_srv,
          state.dnsr_history[dnsr_read].srv, state.dnsr_guide[dnsr_read].srv,
          motion_ok ? NativeView(temporal.motion) : nullptr, state.dnsr_tile_mask_srv, state.refl_source.srv};
      std::array<ID3D11UnorderedAccessView*, 3> uavs = {
          state.dnsr_history[dnsr_write].uav, state.dnsr_variance_uav[dnsr_write], state.dnsr_guide[dnsr_write].uav};
      std::array<ID3D11SamplerState*, 2> samplers = {state.point_sampler, state.linear_sampler};
      // b1 carries the previous frame's scene constants so the shader reads their viewProj_g at the same c16 the game's
      // cb_scene uses at b0.
      std::array<ID3D11Buffer*, 1> prev_scene_cb = {
          hit_reprojection ? state.sky_scene_cb[prev_scene_cb_slot] : nullptr};
      context->CSSetConstantBuffers(1u, 1u, prev_scene_cb.data());
      context->CSSetShaderResources(0u, 10u, srvs.data());
      context->CSSetSamplers(0u, 2u, samplers.data());
      context->CSSetShader(state.dnsr_temporal_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 3u, uavs.data(), nullptr);
      PassBegin(context, profiler::WrvGpuRow::DNSR_TEMPORAL);
      context->Dispatch(trace_groups_x, trace_groups_y, 1u);
      PassEnd(context, profiler::WrvGpuRow::DNSR_TEMPORAL);
      context->CSSetUnorderedAccessViews(0u, 3u, kNullUavs, nullptr);
      context->CSSetSamplers(0u, 2u, kNullSamplers);
      context->CSSetShaderResources(0u, 10u, kNullSrvs);
      context->CSSetConstantBuffers(1u, 1u, kNullCbs);
    }
    if (blur_pass) {
      std::array<ID3D11ShaderResourceView*, 3> srvs = {state.dnsr_history[dnsr_write].srv, state.refl_guide_srv,
                                                       state.dnsr_tile_mask_srv};
      context->CSSetShaderResources(0u, 3u, srvs.data());
      context->CSSetShader(state.dnsr_blur_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.dnsr_spatial.uav, nullptr);
      PassBegin(context, profiler::WrvGpuRow::DNSR_BLUR);
      context->Dispatch(trace_groups_x, trace_groups_y, 1u);
      PassEnd(context, profiler::WrvGpuRow::DNSR_BLUR);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 3u, kNullSrvs);
    }
    trace_result = blur_pass ? state.dnsr_spatial.srv : state.dnsr_history[dnsr_write].srv;
  }

  // Resolve: guided upsample, plus the M3.1 temporal filter in Simple mode, writing the history the lighting shaders read.
  {
    const bool simple_mode = effective_mode == 0u;
    ID3D11ShaderResourceView* motion_view = simple_mode && history_ok ? NativeView(temporal.motion) : nullptr;
    std::array<ID3D11ShaderResourceView*, 8> srvs = {
        state.refl_guide_srv, trace_result, state.refl_trace_distance_srv, inputs.depth, inputs.mrt0,
        motion_view, simple_mode ? state.refl_history[read].srv : nullptr,
        simple_mode ? state.refl_history_guide[read].srv : nullptr};
    std::array<ID3D11UnorderedAccessView*, 2> uavs = {state.refl_history[write].uav, state.refl_history_guide[write].uav};
    std::array<ID3D11SamplerState*, 2> samplers = {state.point_sampler, state.linear_sampler};
    context->CSSetShaderResources(0u, 8u, srvs.data());
    context->CSSetSamplers(0u, 2u, samplers.data());
    context->CSSetShader(state.refl_resolve_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 2u, uavs.data(), nullptr);
    PassBegin(context, profiler::WrvGpuRow::REFL_RESOLVE);
    context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
    PassEnd(context, profiler::WrvGpuRow::REFL_RESOLVE);
    context->CSSetUnorderedAccessViews(0u, 2u, kNullUavs, nullptr);
    context->CSSetSamplers(0u, 2u, kNullSamplers);
    context->CSSetShaderResources(0u, 8u, kNullSrvs);
  }

  state.refl_history_index = write;
  state.refl_history_state = {.frame = temporal.frame, .width = state.screen_w, .height = state.screen_h,
                              .luma_l1 = false, .valid = true};
  if (dnsr_active) {
    state.dnsr_history_index = dnsr_write;
    state.dnsr_history_state = {.frame = temporal.frame, .width = state.refl_w, .height = state.refl_h,
                                .luma_l1 = false, .valid = true};
  }
  state.refl_temporal_active = effective_mode == 0u ? history_ok : (dnsr_active && dnsr_history_ok);
  state.refl_ssr_active = ssr_ready;
  return state.refl_history[write].srv;
}

inline bool IsSupportedLightingHash(WrvGameProfile profile, uint32_t hash) {
  switch (profile) {
    case WrvGameProfile::Kai: return hash == 0x430ED091u || hash == 0xF6C55E5Fu;
    case WrvGameProfile::Sora1st: return hash == 0xFDAAF80Eu;
    case WrvGameProfile::Sora2nd: return hash == 0xCA3D8596u;
    default: return false;
  }
}

inline ID3D11DeviceContext* GetImmediateContext(reshade::api::command_list* cmd_list) {
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return nullptr;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return nullptr;
  return context;
}

// M2.10: the game's lighting draw consumes WRV output, so it is timed as a pair across the draw: the pre-draw shader
// hook opens it after the WRV passes, and the on_drawn hook closes it. Two rows, one for the main lighting pass and one
// for Kai's reflective-surface pass.
inline void BeginConsumerDraw(reshade::api::command_list* cmd_list, profiler::WrvGpuRow row) {
  profiler::Begin(GetImmediateContext(cmd_list), row);
}

inline void EndConsumerDraw(reshade::api::command_list* cmd_list, profiler::WrvGpuRow row) {
  profiler::End(GetImmediateContext(cmd_list), row);
}

// Releasing a debug texture while its SRV is still bound to t53 keeps the resource alive; always unbind first.
inline void UnbindDebug(ID3D11DeviceContext* context) {
  if (context == nullptr || !g_backend.t53_bound) return;
  ID3D11ShaderResourceView* null_view = nullptr;
  context->PSSetShaderResources(53u, 1u, &null_view);
  g_backend.t53_bound = false;
}

// Same rule for the GI consumer at t51: its SRV belongs to a chain that may be destroyed on a toggle or a resize.
inline void UnbindGi(ID3D11DeviceContext* context) {
  if (context == nullptr || !g_backend.t51_bound) return;
  ID3D11ShaderResourceView* null_view = nullptr;
  context->PSSetShaderResources(51u, 1u, &null_view);
  g_backend.t51_bound = false;
}

// t52 points into the reflection history pair, which the chain release destroys.
inline void UnbindSpec(ID3D11DeviceContext* context) {
  if (context == nullptr || !g_backend.t52_bound) return;
  ID3D11ShaderResourceView* null_view = nullptr;
  context->PSSetShaderResources(52u, 1u, &null_view);
  g_backend.t52_bound = false;
}

// Debug target owner: only a selected debug view needs the RGBA16F image, so allocating and releasing it here keeps
// normal play free of its internal-resolution footprint. Every release unbinds t53 first, because a bound SRV keeps the
// texture alive and would leak the allocation.
inline void EnsureDebugTarget(ID3D11Device* device, ID3D11DeviceContext* context, bool want_debug) {
  WrvBackendState& state = g_backend;
  if (!want_debug) {
    state.debug_target_failed = false;
    if (state.debug_tex == nullptr) return;
    UnbindDebug(context);
    state.vram_bytes = state.vram_bytes >= state.debug_bytes ? state.vram_bytes - state.debug_bytes : 0u;
    state.debug_bytes = 0u;
    ReleaseCom(state.debug_uav);
    ReleaseCom(state.debug_srv);
    ReleaseCom(state.debug_tex);
    return;
  }
  if (state.debug_tex != nullptr || state.debug_target_failed || state.screen_w == 0u || state.screen_h == 0u) {
    return;
  }
  const D3D11_TEXTURE2D_DESC debug_desc = {
      .Width = state.screen_w,
      .Height = state.screen_h,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  HRESULT result = device->CreateTexture2D(&debug_desc, nullptr, &state.debug_tex);
  if (SUCCEEDED(result)) result = device->CreateShaderResourceView(state.debug_tex, nullptr, &state.debug_srv);
  if (SUCCEEDED(result)) result = device->CreateUnorderedAccessView(state.debug_tex, nullptr, &state.debug_uav);
  if (FAILED(result)) {
    // Only the debug image is missing here, so this must not latch BACKEND_INIT_FAILED and publish the whole backend as
    // Off. The status names the step and the HRESULT, and the failure is latched so the next draw does not retry.
    state.debug_target_failed = true;
    state.backend_status = std::format("debug_target_failed:hr=0x{:08X}", static_cast<uint32_t>(result));
    g_log_ring.Push(state.frame_index, "wrv", state.backend_status);
    ReleaseCom(state.debug_uav);
    ReleaseCom(state.debug_srv);
    ReleaseCom(state.debug_tex);
    return;
  }
  // Compute writes the debug image before any pass has covered it; an undefined allocation would otherwise reach the
  // game's tonemap as garbage on the first frame.
  const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
  context->ClearUnorderedAccessViewFloat(state.debug_uav, zero);
  state.debug_bytes = static_cast<uint64_t>(state.screen_w) * state.screen_h * 8u;
  state.vram_bytes += state.debug_bytes;
}

// Exact pipeline state is saved and restored around each reissue; the game's draw continues untouched afterwards.
inline bool AdmitVoxelizerDraw(ID3D11DeviceContext* context) {
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  context->IAGetPrimitiveTopology(&topology);
  if (topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
    return false;
  }
  ID3D11GeometryShader* geometry = nullptr;
  context->GSGetShader(&geometry, nullptr, nullptr);
  ID3D11HullShader* hull = nullptr;
  context->HSGetShader(&hull, nullptr, nullptr);
  ID3D11DomainShader* domain = nullptr;
  context->DSGetShader(&domain, nullptr, nullptr);
  std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> stream_output = {};
  context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, stream_output.data());
  bool stream_output_bound = false;
  for (auto* target : stream_output) {
    if (target == nullptr) continue;
    stream_output_bound = true;
    target->Release();
  }
  if (geometry != nullptr) geometry->Release();
  if (hull != nullptr) hull->Release();
  if (domain != nullptr) domain->Release();
  if (stream_output_bound) return false;
  ID3D11PixelShader* pixel_shader = nullptr;
  std::array<ID3D11ClassInstance*, 1> class_instances = {};
  UINT class_instance_count = 1u;
  context->PSGetShader(&pixel_shader, class_instances.data(), &class_instance_count);
  if (pixel_shader != nullptr) pixel_shader->Release();
  if (class_instances[0] != nullptr) class_instances[0]->Release();
  return class_instance_count == 0u;
}

// ---------------------------------------------------------------- reflection probe

// M3.22: the probe is a consumer of the reflection tab, not of the reflection chain. M3.23 traces it for every reflection
// hit, and every failure below is reported as the probe's own reason instead.
inline float ReflectionProbeRange() {
  return std::clamp(std::isfinite(g_refl_probe_range) ? g_refl_probe_range : 64.f, 16.f, 1024.f);
}

// Both probes, the colour cube that matches each of them and the dummy render target the replay rasterizes into. A shape
// change releases and rebuilds them, which the lifecycle turns into a fresh fill.
inline bool EnsureReflectionProbe(ID3D11Device* device, ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  const uint32_t resolution = WrvProbeResolution();
  const uint32_t extra_slots = WrvMultiProbeExtraSlots();
  if (state.probe_tex[0] != nullptr && state.probe_resolution == resolution
      && state.probe_extra_slots == extra_slots) {
    return true;
  }
  ReleaseReflectionProbe(state);
  // M3.23b: one RGBA16F texel per depth texel holds the lit screen colour of that texel's surface. M3.24a gives the cube
  // its full mip chain, so a roughness footprint reads a 2x2 box average of the premultiplied colour.
  uint32_t colour_mips = 1u;
  while ((resolution >> colour_mips) != 0u) colour_mips += 1u;
  if (colour_mips > kProbeColourMipLevels) colour_mips = kProbeColourMipLevels;
  const D3D11_TEXTURE2D_DESC depth_desc = {
      .Width = resolution,
      .Height = resolution,
      .MipLevels = 1u,
      .ArraySize = kWrvFaceCount,
      .Format = DXGI_FORMAT_D24_UNORM_S8_UINT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_DEPTH_STENCIL,
  };
  for (uint32_t probe = 0u; probe < 2u; ++probe) {
    const uint32_t array_slices = (probe == 0u) ? (kWrvFaceCount * (1u + extra_slots)) : kWrvFaceCount;
    const D3D11_TEXTURE2D_DESC probe_desc = {
        .Width = resolution,
        .Height = resolution,
        .MipLevels = 1u,
        .ArraySize = array_slices,
        .Format = DXGI_FORMAT_R32_UINT,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
    };
    const D3D11_TEXTURE2D_DESC colour_desc = {
        .Width = resolution,
        .Height = resolution,
        .MipLevels = colour_mips,
        .ArraySize = array_slices,
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
    };
    HRESULT result = device->CreateTexture2D(&probe_desc, nullptr, &state.probe_tex[probe]);
    if (SUCCEEDED(result)) {
      result = device->CreateShaderResourceView(state.probe_tex[probe], nullptr, &state.probe_srv[probe]);
    }
    if (SUCCEEDED(result)) {
      result = device->CreateUnorderedAccessView(state.probe_tex[probe], nullptr, &state.probe_uav[probe]);
    }
    if (SUCCEEDED(result)) {
      result = device->CreateTexture2D(&colour_desc, nullptr, &state.probe_colour_tex[probe]);
    }
    if (SUCCEEDED(result)) {
      const D3D11_RENDER_TARGET_VIEW_DESC colour_rtv_desc = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY,
          .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = 0u, .ArraySize = kWrvFaceCount},
      };
      result = device->CreateRenderTargetView(state.probe_colour_tex[probe], &colour_rtv_desc,
                                              &state.probe_colour_rtv[probe]);
    }
    if (SUCCEEDED(result)) {
      result = device->CreateShaderResourceView(state.probe_colour_tex[probe], nullptr, &state.probe_colour_srv[probe]);
    }
    if (SUCCEEDED(result)) {
      result = device->CreateTexture2D(&depth_desc, nullptr, &state.probe_depth_tex[probe]);
    }
    if (SUCCEEDED(result)) {
      const D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {
          .Format = DXGI_FORMAT_D24_UNORM_S8_UINT,
          .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY,
          .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = 0u, .ArraySize = kWrvFaceCount},
      };
      result = device->CreateDepthStencilView(state.probe_depth_tex[probe], &dsv_desc, &state.probe_dsv[probe]);
    }
    // The colour write and the gather keep writing mip 0 slices 0..5 through this view; the per-level views below
    // belong to the chain rebuild and intentionally touch only slices 0..5 so extra probe slices stay intact.
    const D3D11_UNORDERED_ACCESS_VIEW_DESC colour_uav_desc = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
        .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = 0u, .ArraySize = kWrvFaceCount},
    };
    if (SUCCEEDED(result)) {
      result = device->CreateUnorderedAccessView(state.probe_colour_tex[probe], &colour_uav_desc,
                                                 &state.probe_colour_uav[probe]);
    }
    for (uint32_t mip = 0u; SUCCEEDED(result) && mip < colour_mips; ++mip) {
      const D3D11_SHADER_RESOURCE_VIEW_DESC mip_srv_desc = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY,
          .Texture2DArray = {.MostDetailedMip = mip, .MipLevels = 1u, .FirstArraySlice = 0u,
                             .ArraySize = kWrvFaceCount},
      };
      const D3D11_UNORDERED_ACCESS_VIEW_DESC mip_uav_desc = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
          .Texture2DArray = {.MipSlice = mip, .FirstArraySlice = 0u, .ArraySize = kWrvFaceCount},
      };
      result = device->CreateShaderResourceView(state.probe_colour_tex[probe], &mip_srv_desc,
                                                &state.probe_colour_mip_srv[probe][mip]);
      if (SUCCEEDED(result)) {
        result = device->CreateUnorderedAccessView(state.probe_colour_tex[probe], &mip_uav_desc,
                                                   &state.probe_colour_mip_uav[probe][mip]);
      }
    }
    if (FAILED(result)) {
      state.probe_reason = std::format("create_failed:hr=0x{:08X}", static_cast<uint32_t>(result));
      g_log_ring.Push(state.frame_index, "wrv", std::format("reflection probe {}", state.probe_reason));
      ReleaseReflectionProbe(state);
      return false;
    }
  }
  if (extra_slots >= 1u) {
    const uint32_t remote_first_slice = extra_slots * kWrvFaceCount;
    const D3D11_SHADER_RESOURCE_VIEW_DESC remote_depth_srv_desc = {
        .Format = DXGI_FORMAT_R32_UINT,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY,
        .Texture2DArray = {.MostDetailedMip = 0u, .MipLevels = 1u, .FirstArraySlice = remote_first_slice,
                           .ArraySize = kWrvFaceCount},
    };
    const D3D11_UNORDERED_ACCESS_VIEW_DESC remote_colour_uav_desc = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
        .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = remote_first_slice, .ArraySize = kWrvFaceCount},
    };
    HRESULT remote_result =
        device->CreateShaderResourceView(state.probe_tex[0], &remote_depth_srv_desc, &state.probe_remote_depth_srv);
    if (SUCCEEDED(remote_result)) {
      remote_result = device->CreateUnorderedAccessView(state.probe_colour_tex[0], &remote_colour_uav_desc,
                                                        &state.probe_remote_colour_uav);
    }
    for (uint32_t mip = 0u; SUCCEEDED(remote_result) && mip < colour_mips; ++mip) {
      const D3D11_SHADER_RESOURCE_VIEW_DESC mip_srv_desc = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY,
          .Texture2DArray = {.MostDetailedMip = mip, .MipLevels = 1u, .FirstArraySlice = remote_first_slice,
                             .ArraySize = kWrvFaceCount},
      };
      const D3D11_UNORDERED_ACCESS_VIEW_DESC mip_uav_desc = {
          .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
          .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
          .Texture2DArray = {.MipSlice = mip, .FirstArraySlice = remote_first_slice, .ArraySize = kWrvFaceCount},
      };
      remote_result = device->CreateShaderResourceView(state.probe_colour_tex[0], &mip_srv_desc,
                                                       &state.probe_remote_colour_mip_srv[mip]);
      if (SUCCEEDED(remote_result)) {
        remote_result = device->CreateUnorderedAccessView(state.probe_colour_tex[0], &mip_uav_desc,
                                                          &state.probe_remote_colour_mip_uav[mip]);
      }
    }
    if (FAILED(remote_result)) {
      state.probe_reason = std::format("create_failed:hr=0x{:08X}", static_cast<uint32_t>(remote_result));
      g_log_ring.Push(state.frame_index, "wrv", std::format("reflection probe {}", state.probe_reason));
      ReleaseReflectionProbe(state);
      return false;
    }
  }
  // A colour cube the screen has not written yet reads as "never seen", never as a stale black surface, on every level so a
  // roughness LOD cannot read an uncleared mip.
  const FLOAT no_colour[4] = {0.f, 0.f, 0.f, 0.f};
  if (context != nullptr) {
    const UINT empty_depth[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
    for (uint32_t probe = 0u; probe < 2u; ++probe) {
      context->ClearUnorderedAccessViewUint(state.probe_uav[probe], empty_depth);
      for (uint32_t mip = 0u; mip < colour_mips; ++mip) {
        if (probe == 0u && extra_slots > 0u) {
          const D3D11_UNORDERED_ACCESS_VIEW_DESC clear_uav_desc = {
              .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
              .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
              .Texture2DArray = {.MipSlice = mip, .FirstArraySlice = 0u,
                                 .ArraySize = kWrvFaceCount * (1u + extra_slots)},
          };
          ID3D11UnorderedAccessView* clear_uav = nullptr;
          if (SUCCEEDED(device->CreateUnorderedAccessView(state.probe_colour_tex[0], &clear_uav_desc, &clear_uav))) {
            context->ClearUnorderedAccessViewFloat(clear_uav, no_colour);
            clear_uav->Release();
          }
        } else {
          context->ClearUnorderedAccessViewFloat(state.probe_colour_mip_uav[probe][mip], no_colour);
        }
      }
    }
  }
  const D3D11_TEXTURE2D_DESC dummy_desc = {
      .Width = resolution,
      .Height = resolution,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = DXGI_FORMAT_R8_UNORM,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_RENDER_TARGET,
  };
  HRESULT result = device->CreateTexture2D(&dummy_desc, nullptr, &state.probe_dummy_tex);
  if (SUCCEEDED(result)) {
    result = device->CreateRenderTargetView(state.probe_dummy_tex, nullptr, &state.probe_dummy_rtv);
  }
  // M3.24h reflecting-floor height probe: a three-element float4 buffer (slot 0 surfaces, slot 1 water, slot 2
  // reflective guide visibility count), its UAV and the CPU readback staging.
  if (SUCCEEDED(result)) {
    const D3D11_BUFFER_DESC floor_desc = {
        .ByteWidth = 3u * 4u * sizeof(float),
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
    };
    result = device->CreateBuffer(&floor_desc, nullptr, &state.probe_floor);
  }
  if (SUCCEEDED(result)) {
    const D3D11_UNORDERED_ACCESS_VIEW_DESC floor_uav_desc = {
        .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = 3u},
    };
    result = device->CreateUnorderedAccessView(state.probe_floor, &floor_uav_desc, &state.probe_floor_uav);
  }
  if (SUCCEEDED(result)) {
    const D3D11_BUFFER_DESC floor_staging = {
        .ByteWidth = 3u * 4u * sizeof(float),
        .Usage = D3D11_USAGE_STAGING,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    result = device->CreateBuffer(&floor_staging, nullptr, &state.probe_floor_staging);
  }
  // Targeted remote probe centroid accumulator (16-byte raw RWByteAddressBuffer) and 2-slot async staging ring.
  if (SUCCEEDED(result)) {
    const D3D11_BUFFER_DESC remote_desc = {
        .ByteWidth = 16u,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
    };
    result = device->CreateBuffer(&remote_desc, nullptr, &state.probe_remote_accum);
  }
  if (SUCCEEDED(result)) {
    const D3D11_UNORDERED_ACCESS_VIEW_DESC remote_uav_desc = {
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = 4u, .Flags = D3D11_BUFFER_UAV_FLAG_RAW},
    };
    result = device->CreateUnorderedAccessView(state.probe_remote_accum, &remote_uav_desc,
                                               &state.probe_remote_accum_uav);
  }
  for (uint32_t slot = 0u; SUCCEEDED(result) && slot < 2u; ++slot) {
    const D3D11_BUFFER_DESC remote_staging_desc = {
        .ByteWidth = 16u,
        .Usage = D3D11_USAGE_STAGING,
        .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
    };
    result = device->CreateBuffer(&remote_staging_desc, nullptr, &state.probe_remote_staging[slot]);
  }
  // Direct-lit auto-calibration accumulator (64-byte raw RWByteAddressBuffer, 2 orientation buckets, GPU-only).
  if (SUCCEEDED(result)) {
    const D3D11_BUFFER_DESC calib_desc = {
        .ByteWidth = 64u,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
        .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
    };
    result = device->CreateBuffer(&calib_desc, nullptr, &state.probe_calib_accum);
  }
  if (SUCCEEDED(result)) {
    const D3D11_UNORDERED_ACCESS_VIEW_DESC calib_uav_desc = {
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
        .Buffer = {.FirstElement = 0u, .NumElements = 16u, .Flags = D3D11_BUFFER_UAV_FLAG_RAW},
    };
    result = device->CreateUnorderedAccessView(state.probe_calib_accum, &calib_uav_desc,
                                               &state.probe_calib_accum_uav);
  }
  if (SUCCEEDED(result)) {
    const D3D11_SHADER_RESOURCE_VIEW_DESC calib_srv_desc = {
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX,
        .BufferEx = {.FirstElement = 0u, .NumElements = 16u, .Flags = D3D11_BUFFEREX_SRV_FLAG_RAW},
    };
    result = device->CreateShaderResourceView(state.probe_calib_accum, &calib_srv_desc,
                                              &state.probe_calib_accum_srv);
  }
  if (FAILED(result)) {
    state.probe_reason = std::format("create_failed:hr=0x{:08X}", static_cast<uint32_t>(result));
    g_log_ring.Push(state.frame_index, "wrv", std::format("reflection probe {}", state.probe_reason));
    ReleaseReflectionProbe(state);
    return false;
  }
  if (context != nullptr) {
    context->ClearUnorderedAccessViewFloat(state.probe_floor_uav, no_colour);
    const UINT zero_uint[4] = {0u, 0u, 0u, 0u};
    context->ClearUnorderedAccessViewUint(state.probe_remote_accum_uav, zero_uint);
    context->ClearUnorderedAccessViewUint(state.probe_calib_accum_uav, zero_uint);
  }
  state.probe_floor_pending = false;
  state.probe_swap_ready = false;
  state.probe_swap_ready_frame = 0u;
  state.probe_front_needs_calibration = false;
  state.probe_remote_staging_pending = {};
  state.probe_remote_staging_idx = 0u;
  state.probe_resolution = resolution;
  state.probe_extra_slots = extra_slots;
  state.probe_colour_mips = colour_mips;
  state.probe_range = ReflectionProbeRange();
  // Front cube array (1 + extra_slots) + shared 6-slice back cube for both depth and colour mip chains, plus the dummy
  // target, 64 B floor buffers and 48 B remote-probe accum/staging buffers.
  uint64_t colour_texels = 0u;
  for (uint32_t mip = 0u; mip < colour_mips; ++mip) {
    const uint64_t side = std::max(resolution >> mip, 1u);
    colour_texels += side * side;
  }
  const uint64_t total_slices = static_cast<uint64_t>(kWrvFaceCount) * (2u + extra_slots);
  state.probe_bytes = static_cast<uint64_t>(resolution) * resolution * (13u * 4u)
      + static_cast<uint64_t>(resolution) * resolution * total_slices * 4u
      + colour_texels * total_slices * 8u + 112u;
  state.vram_bytes += state.probe_bytes;
  return true;
}

// M3.24a: rebuilds one probe's colour mip chain from mip 0, one level at a time, after every write to mip 0. Every coarser
// level is the plain 2x2 box average of the level above, so the chain stays premultiplied and the lookup's roughness LOD
// samples the coverage-weighted colour. The pair unbinds between levels, so no level is read while another is written.
inline void DispatchProbeColourMips(ID3D11DeviceContext* context, uint32_t probe) {
  WrvBackendState& state = g_backend;
  if (context == nullptr || state.probe_colour_mips_cs == nullptr || state.probe_colour_tex[probe] == nullptr) return;
  context->CSSetShader(state.probe_colour_mips_cs, nullptr, 0u);
  PassBegin(context, profiler::WrvGpuRow::REFL_PROBE_MIPS);
  for (uint32_t mip = 1u; mip < state.probe_colour_mips; ++mip) {
    ID3D11ShaderResourceView* source = state.probe_colour_mip_srv[probe][mip - 1u];
    ID3D11UnorderedAccessView* target = state.probe_colour_mip_uav[probe][mip];
    const uint32_t side = std::max(state.probe_resolution >> mip, 1u);
    context->CSSetShaderResources(0u, 1u, &source);
    context->CSSetUnorderedAccessViews(0u, 1u, &target, nullptr);
    context->Dispatch(CeilDiv(side, 8u), CeilDiv(side, 8u), kWrvFaceCount);
    context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 1u, kNullSrvs);
  }
  PassEnd(context, profiler::WrvGpuRow::REFL_PROBE_MIPS);
}

inline bool EnsureGlobalT17ProbeCube(ID3D11Device* device, uint32_t res) {
  WrvBackendState& state = g_backend;
  if (device == nullptr || res == 0u) return false;
  if (state.probe_global_cube_tex != nullptr && state.probe_global_cube_res == res) return true;
  ReleaseGlobalT17ProbeCube(state);

  const D3D11_TEXTURE2D_DESC cube_desc = {
      .Width = res,
      .Height = res,
      .MipLevels = 0u,
      .ArraySize = kWrvFaceCount,
      .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS,
      .MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS,
  };
  HRESULT result = device->CreateTexture2D(&cube_desc, nullptr, &state.probe_global_cube_tex);
  if (SUCCEEDED(result)) {
    const D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE,
        .TextureCube = {.MostDetailedMip = 0u, .MipLevels = static_cast<UINT>(-1)},
    };
    result = device->CreateShaderResourceView(state.probe_global_cube_tex, &srv_desc, &state.probe_global_cube_srv);
  }
  if (SUCCEEDED(result)) {
    const D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {
        .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY,
        .Texture2DArray = {.MipSlice = 0u, .FirstArraySlice = 0u, .ArraySize = kWrvFaceCount},
    };
    result = device->CreateUnorderedAccessView(state.probe_global_cube_tex, &uav_desc, &state.probe_global_cube_uav);
  }
  if (FAILED(result)) {
    ReleaseGlobalT17ProbeCube(state);
    return false;
  }
  state.probe_global_cube_res = res;
  return true;
}

inline ID3D11ShaderResourceView* GetGlobalT17ProbeCubeSrv() {
  const WrvBackendState& state = g_backend;
  if (g_refl_probe_global_t17 < 0.5f || !state.probe_front_valid || DesiredTier() == 0u) return nullptr;
  return state.probe_global_cube_srv;
}

// One static caster replayed into the probe the frame is targeting. Admission and the key are the voxelizer's, so a draw
// the clipmap accepted is the draw the probe accepts; M2.6's AO foliage exclusion is not applied, because it exists to keep
// leaves out of the AO volume the probe does not feed.
struct PendingStaticCacheCapture {
  bool requested = false;
  uint64_t key = 0u;
  int32_t uv_slot = -1;
};

inline void CaptureProbeDraw(ID3D11DeviceContext* context, const internal::DrawCall& call, const WrvIaBuffers& ia,
                             const internal::VertexShaderInfo& vertex, bool shadow, bool ps_has_tex1,
                             SavedReplayPipelineState* shared_saved_state = nullptr,
                             PendingStaticCacheCapture* pending_static_cache = nullptr) {
  WrvBackendState& state = g_backend;
  if (!falcom_capture::CurrentFrameDemand().need_refl_probe) return;
  if (state.probe_tex[0] == nullptr || state.probe_ps == nullptr || state.probe_cb == nullptr) return;
  if (vertex.vs_class != falcom_world::contract::VsClass::Rigid || vertex.character_attached) return;
  if (shadow && (!vertex.shadow_world_compatible || vertex.shadow_cb_slot < 0)) return;
  if (!(call.indirect == false || call.indirect_draw_count == 1u)) return;

  const uint32_t source_tag = shadow ? 0u : 1u;
  const uint64_t key = ComputeStaticKey(context, call, ia, vertex.hash, source_tag, /*include_cb1=*/!shadow);
  const uint32_t target_generation = state.probe_fill_active ? state.probe_back_generation : state.probe_front_generation;
  auto& captured_map = ((state.probe_fill_active && state.probe_fill_is_remote)
                            ? state.probe_remote_captured_generation
                            : state.probe_captured_generation);
  const auto captured = captured_map.find(key);
  if (captured != captured_map.end() && captured->second == target_generation) return;

  const uint32_t draw_cap = static_cast<uint32_t>(std::clamp(std::lround(
      std::isfinite(g_refl_probe_budget) ? g_refl_probe_budget : 128.f), 8L, 512L));
  const uint64_t triangles = StaticDrawTriangles(context, call);
  if (state.probe_frame_captures >= draw_cap
      || !falcom_capture::CanAdmitStaticReplay(falcom_capture::ReplayConsumer::WRV_PROBE)) {
    state.probe_frame_deferred += 1u;
    return;
  }
  if (call.indirect && state.probe_frame_indirect >= kProbeIndirectPerFrame) {
    state.probe_frame_deferred += 1u;
    return;
  }
  if (!call.indirect && shadow && state.probe_frame_shadow_triangles >= kProbeShadowTrianglesPerFrame) {
    state.probe_frame_deferred += 1u;
    return;
  }
  // One oversized single draw per frame, exactly like the voxelizer's wave, so one huge mesh cannot starve the fill.
  if (!call.indirect && state.probe_frame_triangles + triangles > kProbeTrianglesPerFrame
      && state.probe_frame_captures != 0u)
  {
    state.probe_frame_deferred += 1u;
    return;
  }
  if (!AdmitVoxelizerDraw(context)) return;

  ID3D11Buffer* scene_cb = nullptr;
  if (!shadow && vertex.scene_cb_slot >= 0) {
    context->VSGetConstantBuffers(static_cast<UINT>(vertex.scene_cb_slot), 1u, &scene_cb);
    if (scene_cb == nullptr) return;
  }

  const uint32_t target = state.probe_fill_active ? 1u : 0u;
  if (state.probe_colour_rtv[target] == nullptr || state.probe_dsv[target] == nullptr
      || state.probe_depth_state == nullptr || state.probe_blend_state == nullptr) {
    return;
  }
  ID3D11GeometryShader* probe_gs = state.probe_camera_gs;
  if (shadow) {
    probe_gs = state.probe_shadow_gs;
  } else if (vertex.texcoord0_reg >= 1 && vertex.texcoord0_reg <= 6
             && state.probe_camera_uv_gs[static_cast<size_t>(vertex.texcoord0_reg - 1)] != nullptr) {
    probe_gs = state.probe_camera_uv_gs[static_cast<size_t>(vertex.texcoord0_reg - 1)];
  }
  PassBegin(context, profiler::WrvGpuRow::REFL_PROBE_CAPTURE);
  const WrvReplayDraw probe_draw = {
      .geometry_shader = probe_gs,
      .pixel_shader = state.probe_ps,
      .render_target = state.probe_colour_rtv[target],
      .depth_target = state.probe_dsv[target],
      .uavs = {state.probe_uav[target], nullptr, nullptr},
      .uav_count = 1u,
      .rasterizer = state.voxel_rasterizer,
      .depth_state = state.probe_depth_state,
      .blend_state = state.probe_blend_state,
      .constants = state.probe_cb,
      .constants_slot = 9u,
      .ps_clipmap_cb = state.clipmap_cb,
      .bind_ps_scene_cb = true,
      .ps_scene_cb = shadow ? nullptr : scene_cb,
      .ps_lamp_srv = state.lamp_srv,
      .keep_ps_tex1 = !shadow && ps_has_tex1,
      .allow_unculled = state.probe_fill_active,
      .size = state.probe_resolution,
  };
  if (shared_saved_state != nullptr) {
    shared_saved_state->Save(context, shadow, vertex.shadow_cb_slot,
                             /*need_ps_cb0=*/true, /*need_ps_cb9=*/true, /*need_ps_cb11=*/true,
                             /*need_ps_t3=*/state.lamp_srv != nullptr, /*need_ps_t1=*/true);
    IssueReplayDrawWithState(context, call, shadow, vertex.shadow_cb_slot, scene_cb, probe_draw,
                             *shared_saved_state);
  } else {
    ReplayStaticDraw(context, call, shadow, vertex.shadow_cb_slot, scene_cb, probe_draw);
  }
  PassEnd(context, profiler::WrvGpuRow::REFL_PROBE_CAPTURE);
  if (!shadow && falcom_capture::CurrentFrameDemand().need_static_cache
      && state.static_cache_frame_captures < kMaxStaticCacheCapturesPerFrame
      && pending_static_cache != nullptr && !pending_static_cache->requested) {
    const int32_t uv_slot =
        (vertex.texcoord0_reg >= 1 && vertex.texcoord0_reg <= 6) ? (vertex.texcoord0_reg - 1) : -1;
    pending_static_cache->requested = true;
    pending_static_cache->key = key;
    pending_static_cache->uv_slot = uv_slot;
  }
  if (scene_cb != nullptr) scene_cb->Release();

  if (captured_map.size() >= kMaxCapturedEpochEntries) captured_map.clear();
  captured_map.insert_or_assign(key, target_generation);
  if (target == 0u) {
    state.probe_front_mips_dirty = true;
  }
  state.probe_frame_captures += 1u;
  state.probe_total_captures += 1u;
  if (shadow) {
    state.probe_frame_cap_shadow += 1u;
  } else {
    state.probe_frame_cap_camera += 1u;
  }
  if (call.indirect) {
    state.probe_frame_cap_indirect += 1u;
  }
  state.probe_frame_raw_tris += triangles;
  if (falcom_capture::trace::IsActive()) {
    uint64_t geom_key = 0x9E3779B97F4A7C15ull;
    geom_key = falcom_extended_shadows::MixKey64(geom_key, static_cast<uint64_t>(source_tag));
    geom_key = falcom_extended_shadows::MixKey64(geom_key, vertex.hash);
    geom_key = falcom_extended_shadows::MixKey64(geom_key, ia.vertex);
    geom_key = falcom_extended_shadows::MixKey64(
        geom_key, (static_cast<uint64_t>(ia.vertex_offset) << 32u) | ia.vertex_stride);
    geom_key = falcom_extended_shadows::MixKey64(geom_key, ia.index);
    geom_key = falcom_extended_shadows::MixKey64(
        geom_key, (static_cast<uint64_t>(ia.index_offset) << 32u)
                      | static_cast<uint32_t>(call.indexed ? 1u : 0u));
    geom_key = falcom_extended_shadows::MixKey64(
        geom_key, (static_cast<uint64_t>(call.first) << 32u) | call.count);
    auto& trace_geom_map = ((state.probe_fill_active && state.probe_fill_is_remote)
                                ? state.probe_trace_remote_geom_generation
                                : state.probe_trace_geom_generation);
    if (trace_geom_map.size() >= kMaxCapturedEpochEntries) trace_geom_map.clear();
    const auto trace_found = trace_geom_map.find(geom_key);
    if (trace_found != trace_geom_map.end() && trace_found->second == target_generation) {
      state.probe_frame_miss_key_churn += 1u;
    } else {
      state.probe_frame_miss_new_geom += 1u;
      trace_geom_map.insert_or_assign(geom_key, target_generation);
    }
  }
  falcom_capture::RecordStaticReplay(falcom_capture::ReplayConsumer::WRV_PROBE);
  state.probe_frame_triangles = std::min(state.probe_frame_triangles + triangles, kProbeTrianglesPerFrame);
  if (shadow) {
    state.probe_frame_shadow_triangles =
        std::min(state.probe_frame_shadow_triangles + triangles, kProbeShadowTrianglesPerFrame);
  }
  if (call.indirect) state.probe_frame_indirect += 1u;
}

// Saves and restores the IA/VS/PS-t0..t1 state mutated by static_cache::ReplayForProbe and ReplayForVoxel so the game's
// draw stream continues untouched after a cached replay batch.
struct SavedReplayIaVsState {
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ID3D11InputLayout* input_layout = nullptr;
  ID3D11VertexShader* vs = nullptr;
  std::array<ID3D11Buffer*, 8> vbs = {};
  std::array<UINT, 8> vb_strides = {};
  std::array<UINT, 8> vb_offsets = {};
  ID3D11Buffer* ib = nullptr;
  DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
  UINT ib_offset = 0u;
  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> vs_cbs = {};
  std::array<ID3D11ShaderResourceView*, 16> vs_srvs = {};
  std::array<ID3D11ShaderResourceView*, 2> ps_srvs = {};

  void Save(ID3D11DeviceContext* context) {
    context->IAGetPrimitiveTopology(&topology);
    context->IAGetInputLayout(&input_layout);
    context->VSGetShader(&vs, nullptr, nullptr);
    context->IAGetVertexBuffers(0u, static_cast<UINT>(vbs.size()), vbs.data(), vb_strides.data(), vb_offsets.data());
    context->IAGetIndexBuffer(&ib, &ib_format, &ib_offset);
    context->VSGetConstantBuffers(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, vs_cbs.data());
    context->VSGetShaderResources(0u, static_cast<UINT>(vs_srvs.size()), vs_srvs.data());
    context->PSGetShaderResources(0u, static_cast<UINT>(ps_srvs.size()), ps_srvs.data());
  }

  void Restore(ID3D11DeviceContext* context) {
    context->IASetPrimitiveTopology(topology);
    context->IASetInputLayout(input_layout);
    context->VSSetShader(vs, nullptr, 0u);
    context->IASetVertexBuffers(0u, static_cast<UINT>(vbs.size()), vbs.data(), vb_strides.data(), vb_offsets.data());
    context->IASetIndexBuffer(ib, ib_format, ib_offset);
    context->VSSetConstantBuffers(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, vs_cbs.data());
    context->VSSetShaderResources(0u, static_cast<UINT>(vs_srvs.size()), vs_srvs.data());
    context->PSSetShaderResources(0u, static_cast<UINT>(ps_srvs.size()), ps_srvs.data());
    ReleaseCom(input_layout);
    ReleaseCom(vs);
    for (auto*& buffer : vbs) ReleaseCom(buffer);
    ReleaseCom(ib);
    for (auto*& buffer : vs_cbs) ReleaseCom(buffer);
    for (auto*& view : vs_srvs) ReleaseCom(view);
    for (auto*& view : ps_srvs) ReleaseCom(view);
  }
};

inline void CopyProbeSlices(ID3D11DeviceContext* context, uint32_t dst_slice_base, ID3D11Texture2D* src_depth,
                            ID3D11Texture2D* src_colour) {
  WrvBackendState& state = g_backend;
  if (context == nullptr || state.probe_tex[0] == nullptr || src_depth == nullptr) return;
  for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
    const UINT src_sub = D3D11CalcSubresource(0u, face, 1u);
    const UINT dst_sub = D3D11CalcSubresource(0u, dst_slice_base + face, 1u);
    context->CopySubresourceRegion(state.probe_tex[0], dst_sub, 0u, 0u, 0u, src_depth, src_sub, nullptr);
  }
  if (state.probe_colour_tex[0] == nullptr || src_colour == nullptr) return;
  for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
    for (uint32_t mip = 0u; mip < state.probe_colour_mips; ++mip) {
      const UINT src_sub = D3D11CalcSubresource(mip, face, state.probe_colour_mips);
      const UINT dst_sub = D3D11CalcSubresource(mip, dst_slice_base + face, state.probe_colour_mips);
      context->CopySubresourceRegion(state.probe_colour_tex[0], dst_sub, 0u, 0u, 0u, src_colour, src_sub,
                                     nullptr);
    }
  }
}

inline void FinalizeFrontProbeSwap(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  const uint32_t extra_slots = state.probe_extra_slots;
  const uint32_t history_slots =
      (g_wrv_multi_probe_remote >= 0.5f && extra_slots > 0u) ? (extra_slots - 1u) : extra_slots;
  if (history_slots > 0u && state.probe_front_valid) {
    const float min_spacing = std::clamp(
        std::isfinite(g_wrv_multi_probe_spacing) ? g_wrv_multi_probe_spacing : 10.f, 4.f, 32.f);
    const float min_spacing_sq = min_spacing * min_spacing;
    bool spaced = true;
    uint32_t chosen_slot = 0u;
    bool found_empty = false;
    uint64_t oldest_frame = std::numeric_limits<uint64_t>::max();
    for (uint32_t slot = 0u; slot < history_slots; ++slot) {
      if (!state.extra_probe_valid[slot]) {
        if (!found_empty) {
          chosen_slot = slot;
          found_empty = true;
        }
        continue;
      }
      const float hx = state.probe_front_centre[0] - state.extra_probe_centres[slot][0];
      const float hy = state.probe_front_centre[1] - state.extra_probe_centres[slot][1];
      const float hz = state.probe_front_centre[2] - state.extra_probe_centres[slot][2];
      if (hx * hx + hy * hy + hz * hz < min_spacing_sq) {
        spaced = false;
        break;
      }
      if (!found_empty && state.extra_probe_frame[slot] < oldest_frame) {
        oldest_frame = state.extra_probe_frame[slot];
        chosen_slot = slot;
      }
    }
    if (spaced) {
      CopyProbeSlices(context, (chosen_slot + 1u) * kWrvFaceCount, state.probe_tex[0], state.probe_colour_tex[0]);
      state.extra_probe_centres[chosen_slot] = state.probe_front_centre;
      state.extra_probe_valid[chosen_slot] = true;
      state.extra_probe_frame[chosen_slot] = state.frame_index;
    }
  }
  CopyProbeSlices(context, 0u, state.probe_tex[1], state.probe_colour_tex[1]);
  state.probe_front_centre = state.probe_back_centre;
  state.probe_front_forward = state.probe_back_forward;
  state.probe_front_generation = state.probe_back_generation;
  state.probe_front_valid = true;
  state.probe_fill_active = false;
  state.probe_fill_cache_started = false;
  state.probe_front_mips_dirty = false;
  state.probe_front_needs_calibration = false;
  state.probe_swap_ready = false;
  state.probe_swap_ready_frame = 0u;
  state.probe_target = 0u;
  state.probe_swaps += 1u;
  state.probe_swap_frame = state.frame_index;
  state.probe_front_swap_frame = state.frame_index;
}

// Frame-start lifecycle: release when the probe is off, rebuild on a shape change, finish and swap a quiet fill, start a
// fill when there is no valid front probe or the camera left its re-anchor distance, then publish the constants the GS, PS
// and seed pass read.
inline void UpdateReflectionProbe(ID3D11Device* device, ID3D11DeviceContext* context, const float camera_pos[3],
                                  const float* camera_forward) {
  WrvBackendState& state = g_backend;
  std::array<float, 3> forward = {0.f, 0.f, 1.f};
  bool forward_valid = false;
  if (camera_forward != nullptr) {
    const float fx = camera_forward[0];
    const float fy = camera_forward[1];
    const float fz = camera_forward[2];
    const float len_sq = fx * fx + fy * fy + fz * fz;
    if (std::isfinite(len_sq) && len_sq > 1e-6f) {
      const float inv_len = 1.f / std::sqrt(len_sq);
      forward = {fx * inv_len, fy * inv_len, fz * inv_len};
      forward_valid = true;
    }
  }
  // M3.24h: the probe sits near the reflecting floor or water under the camera so it sees what low reflection rays hit.
  // Positive heights are clamped to at least 0.25 m and the centre never goes lower than floor + 0.25 m.
  float desired_centre[3] = {camera_pos[0], camera_pos[1], camera_pos[2]};
  const float probe_height = ReflectionProbeHeight();
  if (probe_height > 0.f && state.probe_floor_valid) {
    const float height = std::max(probe_height, 0.25f);
    desired_centre[1] =
        std::max(std::min(camera_pos[1], state.probe_floor_y + height), state.probe_floor_y + 0.25f);
  }
  // The seed pass and every later capture and debug reader read the same published values, so they share one fill-and-upload
  // path: once before the seed, and once after the lifecycle settles the probe state.
  const auto upload_constants = [&]() {
    WrvProbeCb cb = {};
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      cb.front_centre[axis] = state.probe_front_valid ? state.probe_front_centre[axis] : desired_centre[axis];
      cb.back_centre[axis] = (state.probe_fill_active || state.probe_swap_ready) ? state.probe_back_centre[axis]
                                                                                 : state.probe_front_centre[axis];
    }
    cb.front_centre[3] = state.probe_front_valid ? 1.f : 0.f;
    // wrv_probe_back_centre.w is unused by shaders and the runtime GS, so carry direct-lit capture brightness here.
    cb.back_centre[3] = std::clamp(
        std::isfinite(g_refl_probe_brightness) ? g_refl_probe_brightness : 1.f, 0.25f, 3.0f);
    cb.params[0] = state.probe_range;
    cb.params[1] = static_cast<float>(state.probe_resolution);
    cb.params[2] = static_cast<float>(state.probe_target);
    // M3.23: the trace's own row. The texel angle is one face texel's footprint at unit distance, so the trace can turn a
    // sample's distance into a thickness that covers the texel it actually landed in.
    cb.trace[0] = static_cast<float>(std::clamp<int>(static_cast<int>(std::lround(g_refl_probe_steps)), 16, 256));
    cb.trace[1] = std::clamp(g_refl_probe_thickness, 0.02f, 1.f);
    cb.trace[2] = state.probe_resolution != 0u
        ? (3.14159265358979323846f * 0.5f) / static_cast<float>(state.probe_resolution)
        : 0.f;
    // M3.23b: 1 while Probe Colour fills the colour cube, so the trace pass knows a hit may read it. M3.24a: w scales the
    // colour lookup's mip LOD by the surface roughness.
    cb.trace[3] = g_refl_probe_colour >= 0.5f ? 1.f : 0.f;
    cb.params[3] = std::clamp(g_refl_probe_blur, 0.f, 2.f);
    const uint32_t extra_slots = state.probe_extra_slots;
    const bool remote_enabled = g_wrv_multi_probe_remote >= 0.5f && extra_slots >= 1u;
    const uint32_t remote_slot = remote_enabled ? extra_slots : 0u;
    for (uint32_t slot = 0u; slot < 4u; ++slot) {
      for (uint32_t axis = 0u; axis < 3u; ++axis) {
        cb.extra_centres[slot][axis] = state.extra_probe_centres[slot][axis];
      }
      cb.extra_centres[slot][3] = (slot < extra_slots && state.extra_probe_valid[slot]) ? 1.f : 0.f;
    }
    cb.multi[0] = extra_slots;
    cb.multi[1] = kWrvFaceCount;
    cb.multi[2] = remote_slot;
    cb.multi[3] = (remote_enabled ? 1u : 0u) | (state.probe_fill_is_remote ? 2u : 0u);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (state.probe_cb != nullptr
        && SUCCEEDED(context->Map(state.probe_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, &cb, sizeof(cb));
      context->Unmap(state.probe_cb, 0u);
      state.probe_cb_snapshot = cb;
    }
  };
  const bool wanted = ReflectionsActive() && g_refl_probe >= 0.5f;
  const bool ready = state.probe_ps != nullptr && state.probe_shadow_gs != nullptr && state.probe_camera_gs != nullptr
      && state.probe_seed_cs != nullptr && state.probe_cb != nullptr;
  if (!wanted || !ready) {
    // Turning the probe off, or losing one of its shaders, releases the cubes. The invalid constants published below make
    // both debug views paint magenta instead of sampling a released texture.
    if (state.probe_tex[0] != nullptr) ReleaseReflectionProbe(state);
    state.probe_reason = wanted ? "no_shader" : "off";
  } else {
    const bool shape_change = state.probe_tex[0] != nullptr
        && (state.probe_resolution != WrvProbeResolution() || state.probe_range != ReflectionProbeRange()
            || state.probe_extra_slots != WrvMultiProbeExtraSlots());
    if (shape_change) {
      ReleaseReflectionProbe(state);
      for (uint32_t axis = 0u; axis < 3u; ++axis) desired_centre[axis] = camera_pos[axis];
    }
    if (EnsureReflectionProbe(device, context)) {
      const auto start_fill = [&](const float fill_centre[3], bool is_remote, uint32_t remote_slot) {
        state.probe_generation += 1u;
        state.probe_back_generation = state.probe_generation;
        state.probe_fill_active = true;
        state.probe_swap_ready = false;
        state.probe_swap_ready_frame = 0u;
        state.probe_fill_is_remote = is_remote;
        state.probe_fill_cache_started = false;
        state.probe_fill_remote_slot = is_remote ? remote_slot : 0u;
        state.probe_fill_start_frame = state.frame_index;
        state.probe_target = 1u;
        for (uint32_t axis = 0u; axis < 3u; ++axis) state.probe_back_centre[axis] = fill_centre[axis];
        if (forward_valid) {
          state.probe_back_forward = forward;
        }
        if (is_remote) {
          state.probe_remote_captured_generation.clear();
          state.probe_trace_remote_geom_generation.clear();
        } else {
          state.probe_captured_generation.clear();
          state.probe_trace_geom_generation.clear();
        }
        const UINT empty[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
        context->ClearUnorderedAccessViewUint(state.probe_uav[1], empty);
        if (state.probe_dsv[1] != nullptr) {
          context->ClearDepthStencilView(state.probe_dsv[1], D3D11_CLEAR_DEPTH, 1.f, 0u);
        }
        if (state.probe_colour_rtv[1] != nullptr) {
          const FLOAT clear_colour[4] = {0.f, 0.f, 0.f, 0.f};
          context->ClearRenderTargetView(state.probe_colour_rtv[1], clear_colour);
        }
        // Reproject the previous front depth into the new back cube so frustum-culled off-screen geometry keeps its
        // depth and receives carried-over colour from probe_colour_gather_cs before swap.
        if (!is_remote && state.probe_front_valid && state.probe_seed_cs != nullptr) {
          // The seed re-encodes against the new back centre, so the constants must describe this fill before it runs.
          upload_constants();
          // The seed runs in the middle of the game's draw stream, so its compute bindings are saved and restored like
          // every other WRV dispatch instead of being left behind for the game's own compute pass.
          SavedComputeState saved_compute;
          saved_compute.Save(context);
          ID3D11Buffer* probe_cb = state.probe_cb;
          context->CSSetConstantBuffers(9u, 1u, &probe_cb);
          context->CSSetShaderResources(0u, 1u, &state.probe_srv[0]);
          context->CSSetShader(state.probe_seed_cs, nullptr, 0u);
          context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_uav[1], nullptr);
          PassBegin(context, profiler::WrvGpuRow::REFL_PROBE_SEED);
          context->Dispatch(CeilDiv(state.probe_resolution, 8u), CeilDiv(state.probe_resolution, 8u), kWrvFaceCount);
          PassEnd(context, profiler::WrvGpuRow::REFL_PROBE_SEED);
          saved_compute.Restore(context);
        }
      };

      const auto run_gather_and_mips = [&](bool allow_gather) {
        if (state.probe_colour_tex[1] != nullptr) {
          SavedComputeState saved_compute;
          saved_compute.Save(context);
          if (allow_gather && state.probe_front_valid && state.probe_colour_gather_cs != nullptr
              && state.probe_srv[0] != nullptr && state.probe_colour_srv[0] != nullptr
              && state.probe_srv[1] != nullptr && state.probe_colour_uav[1] != nullptr
              && state.probe_cb != nullptr) {
            std::array<ID3D11ShaderResourceView*, 3> srvs = {
                state.probe_srv[0], state.probe_colour_srv[0], state.probe_srv[1]};
            ID3D11Buffer* probe_cb = state.probe_cb;
            context->CSSetConstantBuffers(9u, 1u, &probe_cb);
            context->CSSetShaderResources(0u, 3u, srvs.data());
            context->CSSetShader(state.probe_colour_gather_cs, nullptr, 0u);
            context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_colour_uav[1], nullptr);
            context->Dispatch(CeilDiv(state.probe_resolution, 8u), CeilDiv(state.probe_resolution, 8u),
                              kWrvFaceCount);
            context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
            context->CSSetShaderResources(0u, 3u, kNullSrvs);
            context->CSSetConstantBuffers(9u, 1u, kNullCbs);
          }
          DispatchProbeColourMips(context, 1u);
          saved_compute.Restore(context);
        }
      };

      // Snapshot previous-frame counters before the reset below so fill completion and static_cache gating both read
      // the frame that just ran.
      const uint32_t prev_deferred = state.probe_frame_deferred;
      const uint32_t prev_cap_camera = state.probe_frame_cap_camera;
      const uint32_t prev_static_replays = state.probe_frame_static_cache_replays;
      const uint64_t prev_raw_tris = state.probe_frame_raw_tris;

      // A fill is done once a whole frame of it captured nothing new and deferred nothing, once all camera draws,
      // deferred draws, and static_cache replays are finished, or once it ran the frame cap: a key that changes every
      // frame (constant-buffer or indirect argument offsets) would otherwise keep it running.
      if (state.probe_fill_active) {
        const uint64_t fill_frames = state.frame_index >= state.probe_fill_start_frame
            ? state.frame_index - state.probe_fill_start_frame
            : 0u;
        const bool quiet = state.probe_frame_captures == 0u && state.probe_frame_deferred == 0u;
        const bool cache_ready_to_finish =
            !falcom_capture::CurrentFrameDemand().need_static_cache || state.probe_fill_cache_started;
        const bool live_and_cache_done = fill_frames >= 2u && prev_deferred == 0u && prev_cap_camera == 0u
                                         && prev_static_replays == 0u && cache_ready_to_finish;
        const uint64_t max_fill_frames =
            (state.probe_fill_is_remote ? kRemoteProbeFillMaxFrames : kProbeFillMaxFrames);
        if ((fill_frames >= 1u && quiet) || live_and_cache_done || fill_frames >= max_fill_frames) {
          const uint32_t extra_slots = state.probe_extra_slots;
          if (state.probe_fill_is_remote) {
            run_gather_and_mips(false);
            if (extra_slots >= 1u) {
              const uint32_t remote_slot = std::clamp(state.probe_fill_remote_slot, 1u, extra_slots);
              CopyProbeSlices(context, remote_slot * kWrvFaceCount, state.probe_tex[1], state.probe_colour_tex[1]);
              state.extra_probe_centres[remote_slot - 1u] = state.probe_back_centre;
              state.extra_probe_valid[remote_slot - 1u] = true;
              state.extra_probe_frame[remote_slot - 1u] = state.frame_index;
            }
            state.probe_fill_is_remote = false;
            state.probe_fill_cache_started = false;
            state.probe_fill_remote_slot = 0u;
            state.probe_fill_active = false;
            state.probe_target = 0u;
          } else if (g_refl_probe_colour >= 0.5f && state.typed_uav_load && state.probe_colour_cs != nullptr
                     && state.probe_colour_uav[1] != nullptr && state.probe_srv[1] != nullptr) {
            // Defer the front-cube swap until OnProbeColourCapture runs gather, calibration, response=1.0 screen
            // capture, and mips on probe[1] so probe[0] never displays raw uncalibrated colour.
            state.probe_fill_active = false;
            state.probe_fill_cache_started = false;
            state.probe_swap_ready = true;
            state.probe_swap_ready_frame = state.frame_index;
            state.probe_target = 0u;
          } else {
            run_gather_and_mips(true);
            FinalizeFrontProbeSwap(context);
          }
        }
      }
      if (state.probe_swap_ready && state.frame_index >= state.probe_swap_ready_frame + 2u) {
        // Fallback safety: if tonemap/OnProbeColourCapture did not run for 2+ frames, finalize without getting stuck.
        run_gather_and_mips(true);
        FinalizeFrontProbeSwap(context);
      }
      state.probe_frame_captures = 0u;
      state.probe_frame_deferred = 0u;
      state.probe_frame_indirect = 0u;
      state.probe_frame_triangles = 0u;
      state.probe_frame_shadow_triangles = 0u;
      state.probe_frame_cap_shadow = 0u;
      state.probe_frame_cap_camera = 0u;
      state.probe_frame_cap_indirect = 0u;
      state.probe_frame_miss_new_geom = 0u;
      state.probe_frame_miss_key_churn = 0u;
      state.probe_frame_static_cache_replays = 0u;
      state.probe_frame_raw_tris = 0u;
      if (!falcom_capture::trace::IsActive()) {
        if (!state.probe_trace_geom_generation.empty()) state.probe_trace_geom_generation.clear();
        if (!state.probe_trace_remote_geom_generation.empty()) state.probe_trace_remote_geom_generation.clear();
      }

      if (!state.probe_fill_active && !state.probe_swap_ready) {
        if (state.probe_front_mips_dirty && state.probe_colour_tex[0] != nullptr) {
          SavedComputeState saved_compute;
          saved_compute.Save(context);
          DispatchProbeColourMips(context, 0u);
          saved_compute.Restore(context);
          state.probe_front_mips_dirty = false;
        }
        const bool probe_demanded = falcom_capture::CurrentFrameDemand().need_refl_probe;
        bool start = probe_demanded && !state.probe_front_valid;
        if (probe_demanded && !start) {
          const float dx = desired_centre[0] - state.probe_front_centre[0];
          const float dy = desired_centre[1] - state.probe_front_centre[1];
          const float dz = desired_centre[2] - state.probe_front_centre[2];
          const float reanchor =
              std::clamp(std::isfinite(g_refl_probe_reanchor) ? g_refl_probe_reanchor : 3.f, 0.2f, 8.f);
          start = std::sqrt(dx * dx + dy * dy + dz * dz) > reanchor;
          if (!start && forward_valid && std::isfinite(g_refl_probe_rotate_angle)
              && g_refl_probe_rotate_angle > 0.5f) {
            const float dot_forward = std::clamp(
                forward[0] * state.probe_front_forward[0] + forward[1] * state.probe_front_forward[1]
                    + forward[2] * state.probe_front_forward[2],
                -1.f, 1.f);
            constexpr float kRadToDeg = 57.2957795130823208768f;
            if (std::acos(dot_forward) * kRadToDeg > g_refl_probe_rotate_angle) {
              start = true;
            }
          }
          if (!start && std::isfinite(g_refl_probe_refresh_interval) && g_refl_probe_refresh_interval >= 1.f) {
            const uint64_t interval_frames = static_cast<uint64_t>(std::lround(g_refl_probe_refresh_interval));
            if (state.frame_index >= state.probe_front_swap_frame
                && state.frame_index - state.probe_front_swap_frame >= interval_frames) {
              start = true;
            }
          }
          // M3.24i: a fill that settled before the floor was measured can sit sunk below the floor; re-anchor as soon as
          // the floor is known to be above the front probe.
          if (!start && probe_height > 0.f && state.probe_floor_valid
              && state.probe_front_centre[1] < state.probe_floor_y + 0.25f) {
            start = true;
          }
        }
        if (start) {
          start_fill(desired_centre, false, 0u);
        } else if (probe_demanded && state.probe_remote_pending && g_wrv_multi_probe_remote >= 0.5f
                   && state.probe_extra_slots >= 1u) {
          start_fill(state.probe_remote_pending_centre.data(), true, state.probe_extra_slots);
          state.probe_remote_anchor_cam = {camera_pos[0], camera_pos[1], camera_pos[2]};
          state.probe_remote_anchor_valid = true;
          state.probe_remote_pending = false;
        }
      }
      // Static mesh cache replay for an active probe fill (primary or remote): populates frustum-culled static
      // geometry into the capture back buffer probe_tex[1]. Wait until Frame 1+ with no deferred live draws and light
      // raw triangle volume so cached replays never stack on top of a heavy live capture frame.
      const uint64_t fill_frames_post = (state.frame_index >= state.probe_fill_start_frame)
          ? (state.frame_index - state.probe_fill_start_frame)
          : 0u;
      if (state.probe_fill_active && falcom_capture::CurrentFrameDemand().need_static_cache
          && fill_frames_post >= 1u && prev_deferred == 0u && prev_raw_tris < 80000u
          && state.static_cache_last_probe_replay_frame != state.frame_index
          && state.probe_colour_rtv[1] != nullptr && state.probe_dsv[1] != nullptr
          && state.probe_depth_state != nullptr && state.probe_blend_state != nullptr
          && state.probe_ps != nullptr && state.probe_cb != nullptr) {
        state.probe_fill_cache_started = true;
        state.static_cache_last_probe_replay_frame = state.frame_index;
        upload_constants();
        SavedReplayIaVsState saved_ia_vs;
        saved_ia_vs.Save(context);
        PassBegin(context, profiler::WrvGpuRow::REFL_PROBE_CACHE_REPLAY);
        static_cache::ReplayForProbe(
            context, state.probe_back_generation, 10u, 60000u,
            [&](const static_cache::StaticMeshEntry& entry) {
              state.probe_frame_static_cache_replays += 1u;
              ID3D11GeometryShader* probe_gs = state.probe_camera_gs;
              if (entry.from_shadow) {
                probe_gs = state.probe_shadow_gs;
              } else if (entry.uv_slot >= 0 && entry.uv_slot < 6
                         && state.probe_camera_uv_gs[static_cast<size_t>(entry.uv_slot)] != nullptr) {
                probe_gs = state.probe_camera_uv_gs[static_cast<size_t>(entry.uv_slot)];
              }
              ID3D11Buffer* scene_cb = (!entry.from_shadow && entry.scene_cb_slot >= 0
                                        && entry.scene_cb_slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT)
                  ? entry.vs_cbs[static_cast<size_t>(entry.scene_cb_slot)]
                  : nullptr;
              const internal::DrawCall replay_call = {
                  .indexed = entry.indexed,
                  .indirect = entry.indirect,
                  .count = entry.count,
                  .instance_count = entry.instance_count,
                  .first = entry.first,
                  .vertex_offset = static_cast<uint32_t>(entry.vertex_offset),
                  .first_instance = entry.first_instance,
                  .arguments = entry.indirect ? static_cache::GetIndirectArgsPool() : nullptr,
                  .arguments_offset = entry.indirect ? (entry.indirect_args_slot * static_cache::kIndirectArgsStrideBytes) : 0u,
              };
              const WrvReplayDraw probe_draw = {
                  .geometry_shader = probe_gs,
                  .pixel_shader = state.probe_ps,
                  .render_target = state.probe_colour_rtv[1],
                  .depth_target = state.probe_dsv[1],
                  .uavs = {state.probe_uav[1], nullptr, nullptr},
                  .uav_count = 1u,
                  .rasterizer = state.voxel_rasterizer,
                  .depth_state = state.probe_depth_state,
                  .blend_state = state.probe_blend_state,
                  .constants = state.probe_cb,
                  .constants_slot = 9u,
                  .ps_clipmap_cb = state.clipmap_cb,
                  .bind_ps_scene_cb = true,
                  .ps_scene_cb = scene_cb,
                  .ps_lamp_srv = state.lamp_srv,
                  .keep_ps_tex1 = entry.ps_albedo1_srv != nullptr,
                  .size = state.probe_resolution,
              };
              ReplayStaticDraw(context, replay_call, entry.from_shadow, entry.shadow_cb_slot, scene_cb, probe_draw);
            });
        PassEnd(context, profiler::WrvGpuRow::REFL_PROBE_CACHE_REPLAY);
        saved_ia_vs.Restore(context);
      }
      state.probe_reason = state.probe_fill_active ? (state.probe_fill_is_remote ? "filling_remote" : "filling")
                                                   : (state.probe_swap_ready ? "finalizing"
                                                                             : (state.probe_front_valid ? "ok" : "empty"));
    }
  }

  upload_constants();
}

inline void CaptureStaticDraw(ID3D11DeviceContext* context, const internal::DrawCall& call, const WrvIaBuffers& ia,
                              const internal::VertexShaderInfo& vertex, bool shadow, bool ps_has_tex1,
                              SavedReplayPipelineState* shared_saved_state = nullptr,
                              bool reserve_probe_slots = false,
                              PendingStaticCacheCapture* pending_static_cache = nullptr) {
  WrvBackendState& state = g_backend;
  // Only rigid casters are voxelized: skinned, wind and animated geometry is re-issued from a stale pose and bakes a
  // permanent trail, so it must never enter the static cache.
  if (vertex.vs_class != falcom_world::contract::VsClass::Rigid || vertex.character_attached) return;
  if (shadow && (!vertex.shadow_world_compatible || vertex.shadow_cb_slot < 0)) return;
  if (!(call.indirect == false || call.indirect_draw_count == 1u)) return;

  const uint32_t source_tag = shadow ? 0u : 1u;
  const uint64_t key = ComputeStaticKey(context, call, ia, vertex.hash, source_tag);
  const bool first_this_frame = state.frame_keys.insert(key).second;
  if (!first_this_frame) {
    if (shadow) {
      state.frame_shadow_dedup_hits += 1u;
      state.total_shadow_dedup += 1u;
    }
    return;
  }
  const auto captured = state.captured_epoch.find(key);
  if (captured != state.captured_epoch.end() && captured->second == state.capture_wave_epoch) {
    state.frame_cache_hits += 1u;
    state.total_cache_hits += 1u;
    return;
  }

  // Only a direct draw has a CPU-side primitive count; an indirect draw is charged to its own draw cap instead.
  const uint64_t triangles = StaticDrawTriangles(context, call);
  const bool burst = state.recapture_wave_active && state.recapture_burst;
  const bool custom = state.tier == static_cast<uint32_t>(WrvTier::Custom);
  const uint32_t draw_cap = custom
      ? static_cast<uint32_t>(std::clamp(std::lround(burst ? g_custom_applied.burst_draws
                                                           : g_custom_applied.steady_draws),
                                         1L, 4096L))
      : (burst ? kBurstReissuesPerFrame : kSteadyReissuesPerFrame);
  const uint32_t indirect_cap = custom
      ? static_cast<uint32_t>(std::clamp(std::lround(burst ? g_custom_applied.burst_indirect
                                                           : g_custom_applied.steady_indirect),
                                         1L, 4096L))
      : (burst ? kBurstIndirectReissuesPerFrame : kSteadyIndirectReissuesPerFrame);
  const uint64_t triangle_cap = custom
      ? static_cast<uint64_t>(std::clamp(std::lround(burst ? g_custom_applied.burst_triangles
                                                           : g_custom_applied.steady_triangles),
                                         1L, 100000000L))
      : (burst ? kBurstReissueTrianglesPerFrame : kSteadyReissueTrianglesPerFrame);
  if (state.frame_reissues >= draw_cap
      || !falcom_capture::CanAdmitStaticReplay(falcom_capture::ReplayConsumer::WRV_VOXEL)) {
    state.recapture_pending = true;
    return;
  }
  if (call.indirect && state.frame_indirect_reissues >= indirect_cap) {
    state.recapture_pending = true;
    return;
  }
  // Exactly one oversized single-draw exemption per frame keeps one huge mesh from starving the wave entirely; any
  // further oversized draw is deferred to the next frame.
  bool oversized = false;
  if (!call.indirect && state.frame_reissue_triangles + triangles > triangle_cap) {
    if (state.frame_reissues != 0u) {
      state.recapture_pending = true;
      return;
    }
    oversized = true;
  }
  // M2.4: the admitted reissue, admission included. A few per frame, so the two clock reads never matter.
  const SpikeScope reissue_scope(&state.spike_frame.reissue_us);
  if (!AdmitVoxelizerDraw(context)) return;

  ID3D11Buffer* scene_cb = nullptr;
  if (!shadow && vertex.scene_cb_slot >= 0) {
    context->VSGetConstantBuffers(static_cast<UINT>(vertex.scene_cb_slot), 1u, &scene_cb);
    if (scene_cb == nullptr) return;
  }

  // M2.10: the voxelizer draw is one profiler row per caster class; the ring sums every reissue in the frame.
  const profiler::WrvGpuRow voxelize_row =
      (shadow ? profiler::WrvGpuRow::VOXELIZE_SHADOW : profiler::WrvGpuRow::VOXELIZE_CAMERA);
  PassBegin(context, voxelize_row);
  const WrvReplayDraw voxelize_draw = {
      .geometry_shader = shadow ? state.voxelize_shadow_gs : state.voxelize_camera_gs,
      .pixel_shader = state.voxelize_ps,
      .render_target = state.dummy_rtv,
      .uavs = {state.albedo_uav, state.normal_uav, state.octant_raw_uav},
      .uav_count = 3u,
      .rasterizer = state.voxel_rasterizer,
      .depth_state = state.voxel_depth_state,
      .blend_state = state.voxel_blend_state,
      .constants = state.clipmap_cb,
      .constants_slot = 11u,
      .allow_unculled = state.recapture_wave_active && state.recapture_burst,
      .size = std::max(state.grid[0], state.grid[2]),
  };
  if (shared_saved_state != nullptr) {
    shared_saved_state->Save(context, shadow, vertex.shadow_cb_slot,
                             /*need_ps_cb0=*/reserve_probe_slots,
                             /*need_ps_cb9=*/reserve_probe_slots,
                             /*need_ps_cb11=*/true,
                             /*need_ps_t3=*/reserve_probe_slots && state.lamp_srv != nullptr,
                             /*need_ps_t1=*/reserve_probe_slots);
    IssueReplayDrawWithState(context, call, shadow, vertex.shadow_cb_slot, scene_cb, voxelize_draw,
                             *shared_saved_state);
  } else {
    ReplayStaticDraw(context, call, shadow, vertex.shadow_cb_slot, scene_cb, voxelize_draw);
  }
  PassEnd(context, voxelize_row);
  if (!shadow && falcom_capture::CurrentFrameDemand().need_static_cache
      && state.static_cache_frame_captures < kMaxStaticCacheCapturesPerFrame) {
    const int32_t uv_slot =
        (vertex.texcoord0_reg >= 1 && vertex.texcoord0_reg <= 6) ? (vertex.texcoord0_reg - 1) : -1;
    if (pending_static_cache != nullptr && shared_saved_state != nullptr) {
      if (!pending_static_cache->requested) {
        pending_static_cache->requested = true;
        pending_static_cache->key = key;
        pending_static_cache->uv_slot = uv_slot;
      }
    } else if (!call.indirect) {
      ID3D11Device* cache_device = nullptr;
      context->GetDevice(&cache_device);
      if (cache_device != nullptr) {
        const uint32_t max_entries = static_cast<uint32_t>(std::clamp(
            std::lround(std::isfinite(g_wrv_static_mesh_cache_max) ? g_wrv_static_mesh_cache_max : 512.f), 64L, 2048L));
        static_cache::CaptureDraw(cache_device, context, state.frame_index, key, call.indexed, call.count,
                                  call.instance_count, call.first, static_cast<int32_t>(call.vertex_offset),
                                  call.first_instance, shadow, vertex.scene_cb_slot, vertex.shadow_cb_slot, max_entries,
                                  state.static_cache_copy_cs, uv_slot, ps_has_tex1);
        state.static_cache_frame_captures += 1u;
        cache_device->Release();
      }
    }
  }
  if (scene_cb != nullptr) scene_cb->Release();

  state.captured_epoch.insert_or_assign(key, state.capture_wave_epoch);
  state.frame_reissues += 1u;
  falcom_capture::RecordStaticReplay(falcom_capture::ReplayConsumer::WRV_VOXEL);
  state.frame_reissue_triangles = std::min(state.frame_reissue_triangles + triangles, triangle_cap);
  state.frame_uncaptured_seen += 1u;
  if (oversized) state.frame_oversized_reissues += 1u;
  if (call.indirect) {
    state.frame_indirect_reissues += 1u;
    state.total_reissue_indirect += 1u;
  } else {
    state.total_reissue_direct += 1u;
  }
}

// M4.2a: binds the compute constants, scene inputs and shared trace shader for wrv_forward_trace. Callers guard the
// scene copy, retained lighting inputs and output targets.
inline void BindForwardTraceState(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  BindComputeConstants(context, state.sky_scene_cb[state.sky_scene_cb_index]);
  context->CSSetConstantBuffers(9u, 1u, &state.probe_cb);
  context->CSSetConstantBuffers(10u, 1u, &state.reflection_cb);

  const uint32_t colour_source = static_cast<uint32_t>(
      std::clamp<int>(static_cast<int>(std::lround(g_refl_ssr_colour_source)), 0, 1));
  const bool scene_valid =
      state.scene_color_srv != nullptr && state.scene_color_copied_frame + 1u == state.frame_index;
  ID3D11ShaderResourceView* const colour =
      colour_source == 0u ? (scene_valid ? state.scene_color_srv : state.radiance_srv) : state.radiance_srv;
  // M4.2d: t8 stays unbound so a forward reflection miss never falls back to the game's inaccurate environment cube.
  ID3D11ShaderResourceView* const scene_srvs[8] = {
      state.last_depth_srv, state.last_mrt0_srv, state.hiz_srv, colour, state.last_motion_srv, nullptr,
      state.sky_resolved.srv, nullptr};
  context->CSSetShaderResources(1u, 8u, scene_srvs);
  ID3D11ShaderResourceView* const refl_tail[3] = {
      g_refl_cache >= 0.5f ? state.refl_cache_srv : nullptr, state.probe_srv[0], state.probe_colour_srv[0]};
  context->CSSetShaderResources(16u, 3u, refl_tail);
  ID3D11ShaderResourceView* const face_views[6] = {state.face_srv[0], state.face_srv[1], state.face_srv[2],
                                                   state.face_srv[3], state.face_srv[4], state.face_srv[5]};
  context->CSSetShaderResources(10u, 6u, face_views);
  ID3D11SamplerState* const samplers[3] = {state.face_sampler, state.linear_sampler, state.point_sampler};
  context->CSSetSamplers(0u, 3u, samplers);
  context->CSSetShader(state.forward_trace_cs, nullptr, 0u);
}

// M4.2c: runs the Pass-0 u7 export, wrv_forward_trace and the Pass-1 + delta resolve for one forward reflection list.
// Both lists share this pipeline; the game pass never binds u7.
inline void RunForwardReplayPipeline(ID3D11DeviceContext* context, bool is_glass) {
  WrvBackendState& state = g_backend;
  if (context == nullptr) return;
  if (DesiredTier() == 0u || falcom_world::pt::PtRequested()) return;
  if (is_glass ? !WrvForwardGlassOn() : !WrvForwardCharactersOn()) return;
  const uint64_t frame = state.frame_index;
  const uint64_t forward_frame = internal::g_render.frame;
  const uint32_t draw_count = is_glass ? g_forward.glass_draw_count : g_forward.draw_count;
  const uint64_t replay_frame = is_glass ? g_forward.glass_replay_frame : g_forward.replay_frame;
  WrvForwardTarget* const lod_target = is_glass ? &g_forward.lod_transparent : &g_forward.lod_opaque;
  WrvForwardTarget* const frr_target = is_glass ? &g_forward.frr_glass : &g_forward.frr_char;
  WrvForwardTarget* const history_target = is_glass ? &g_forward.frr_glass_history : &g_forward.frr_char_history;
  WrvForwardTarget* const depth_history_target =
      is_glass ? &g_forward.frr_glass_depth_history : &g_forward.frr_char_depth_history;
  if (draw_count == 0u || g_forward.stats_frame != forward_frame || replay_frame == forward_frame
      || lod_target->uav == nullptr || lod_target->srv == nullptr || frr_target->srv == nullptr
      || frr_target->uav == nullptr) {
    return;
  }
  if (state.forward_trace_cs == nullptr || state.reflection_cb == nullptr || state.hiz_srv == nullptr
      || state.sky_scene_cb[state.sky_scene_cb_index] == nullptr
      || state.sky_scene_cb_frame[state.sky_scene_cb_index] != frame || state.last_depth_srv == nullptr
      || state.last_mrt0_srv == nullptr) {
    return;
  }
  const uint32_t internal_w = state.screen_w;
  const uint32_t internal_h = state.screen_h;
  if (internal_w == 0u || internal_h == 0u) return;
  const bool depth_inverted = internal::g_render.depth_inverted;

  PassBegin(context, profiler::WrvGpuRow::FORWARD_REPLAY);
  const bool exported = RunForwardReplayExportPass(context, is_glass, depth_inverted);
  PassEnd(context, profiler::WrvGpuRow::FORWARD_REPLAY);
  if (!exported) return;

  SavedComputeState saved_compute;
  saved_compute.Save(context);

  const auto upload_scene_refl_cb = [context, &state](const WrvReflectionCb& source, uint32_t hiz_stage) {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(context->Map(state.reflection_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) return;
    WrvReflectionCb cb = source;
    cb.ssr_flags[3] = hiz_stage;
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(state.reflection_cb, 0u);
  };
  const bool water_hiz_clobbered = is_glass && state.water_refl_active;
  bool glass_hiz_restored = false;
  if (water_hiz_clobbered && state.last_scene_refl_cb_valid) {
    upload_scene_refl_cb(state.last_scene_refl_cb, 0u);
    // M4.2d: the water trace leaves the shared pyramid at the smaller water-layer slice; rebuild the full-resolution
    // depth pyramid from the retained scene depth so glass SSR marches full-res Hi-Z.
    if (g_refl_forward_ssr >= 0.5f && state.hiz_cs != nullptr && state.hiz_levels > 0u
        && state.last_depth_srv != nullptr) {
      const uint32_t hiz_w = CeilDiv(internal_w, 512u) * 512u;
      const uint32_t hiz_h = CeilDiv(internal_h, 512u) * 512u;
      ID3D11Buffer* reflection_cb = state.reflection_cb;
      context->CSSetConstantBuffers(10u, 1u, &reflection_cb);
      std::array<ID3D11UnorderedAccessView*, 6> lower_uavs = {state.hiz.uav[0], state.hiz.uav[1], state.hiz.uav[2],
                                                              state.hiz.uav[3], state.hiz.uav[4], state.hiz.uav[5]};
      context->CSSetShaderResources(0u, 1u, &state.last_depth_srv);
      context->CSSetShader(state.hiz_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 6u, lower_uavs.data(), nullptr);
      context->Dispatch(CeilDiv(hiz_w, 32u), CeilDiv(hiz_h, 32u), 1u);
      context->CSSetUnorderedAccessViews(0u, 6u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 1u, kNullSrvs);
      if (state.hiz_mip_srv[5] != nullptr) {
        upload_scene_refl_cb(state.last_scene_refl_cb, 1u);
        std::array<ID3D11UnorderedAccessView*, 6> upper_uavs = {state.hiz.uav[6], state.hiz.uav[7],
                                                                state.hiz.uav[8], state.hiz.uav[9], nullptr, nullptr};
        const uint32_t level5_w = std::max(1u, hiz_w >> 5u);
        const uint32_t level5_h = std::max(1u, hiz_h >> 5u);
        context->CSSetShaderResources(0u, 1u, &state.hiz_mip_srv[5]);
        context->CSSetShader(state.hiz_cs, nullptr, 0u);
        context->CSSetUnorderedAccessViews(0u, 6u, upper_uavs.data(), nullptr);
        context->Dispatch(CeilDiv(level5_w, 32u), CeilDiv(level5_h, 32u), 1u);
        context->CSSetUnorderedAccessViews(0u, 6u, kNullUavs, nullptr);
        context->CSSetShaderResources(0u, 1u, kNullSrvs);
        upload_scene_refl_cb(state.last_scene_refl_cb, 0u);
      }
      glass_hiz_restored = true;
    }
  }
  // M4.2e: t8 is unbound on the forward trace, so zero refl_miss.z (keeping refl_miss.w for the roughness mip decode)
  // and restore the scene reflection constants after the dispatch.
  if (state.last_scene_refl_cb_valid) {
    WrvReflectionCb forward_cb = state.last_scene_refl_cb;
    forward_cb.miss[2] = 0.0f;
    upload_scene_refl_cb(forward_cb, 0u);
  }
  BindForwardTraceState(context);
  WrvPassCb pass = {};
  const bool forward_half_res = g_refl_forward_half_res >= 0.5f;
  pass.flags[1] = is_glass ? 0u : 1u;
  pass.flags[2] = (g_refl_forward_ssr >= 0.5f && (!water_hiz_clobbered || glass_hiz_restored)) ? 1u : 0u;
  pass.flags[3] = forward_half_res ? 1u : 0u;
  pass.ao_params[0] = is_glass ? g_refl_forward_glass_opacity : g_refl_forward_intensity;
  pass.ao_params[1] = is_glass ? g_refl_forward_glass_roughness : g_refl_forward_roughness;
  pass.ao_params[2] = std::clamp(g_refl_forward_blur, 0.f, 1.f);
  pass.ao_params[3] = std::clamp(g_refl_forward_sky_miss, 0.f, 2.f);
  pass.micro_params[0] = std::clamp(g_refl_forward_temporal, 0.f, 0.95f);
  UploadPassConstants(context, pass);
  const bool forward_filter = state.forward_filter_cs != nullptr && g_forward.frr_scratch.uav != nullptr
                              && g_forward.frr_scratch.srv != nullptr;
  const bool forward_temporal = state.forward_temporal_cs != nullptr && state.last_motion_srv != nullptr
                                && history_target->srv != nullptr && depth_history_target->srv != nullptr
                                && g_forward.frr_scratch.uav != nullptr && g_forward.frr_scratch.texture != nullptr
                                && g_forward.frr_depth_scratch.uav != nullptr
                                && g_forward.frr_depth_scratch.texture != nullptr && frr_target->texture != nullptr;
  const bool allow_temporal = forward_temporal && g_refl_forward_temporal > 1e-4f
                              && !(is_glass && g_forward.glass_history_frame == forward_frame);
  ID3D11UnorderedAccessView* const trace_target = forward_filter ? g_forward.frr_scratch.uav : frr_target->uav;
  context->CSSetShaderResources(0u, 1u, &lod_target->srv);
  context->CSSetUnorderedAccessViews(0u, 1u, &trace_target, nullptr);
  PassBegin(context, profiler::WrvGpuRow::FORWARD_TRACE);
  context->Dispatch(CeilDiv(forward_half_res ? CeilDiv(internal_w, 2u) : internal_w, 8u),
                    CeilDiv(forward_half_res ? CeilDiv(internal_h, 2u) : internal_h, 8u), 1u);
  if (forward_filter) {
    context->CSSetUnorderedAccessViews(0u, 1u, &frr_target->uav, nullptr);
    ID3D11ShaderResourceView* const filter_views[4] = {g_forward.frr_scratch.srv, lod_target->srv,
                                                       state.last_depth_srv, state.last_mrt0_srv};
    context->CSSetShaderResources(0u, 4u, filter_views);
    context->CSSetShader(state.forward_filter_cs, nullptr, 0u);
    context->Dispatch(CeilDiv(internal_w, 8u), CeilDiv(internal_h, 8u), 1u);
  }
  // Targeted remote probe placement: every 15 frames accumulate missed/occluded distant reflective pixels into a
  // 16-byte raw buffer and read back the previous staging slot with DO_NOT_WAIT (zero GPU stall).
  const uint32_t ridx = (state.probe_extra_slots >= 1u ? (state.probe_extra_slots - 1u) : 0u);
  const uint64_t remote_interval = (state.extra_probe_valid[ridx] ? 15u : 4u);
  if (is_glass && g_wrv_multi_probe_remote >= 0.5f && state.probe_extra_slots >= 1u
      && state.probe_remote_target_cs != nullptr && state.probe_remote_accum != nullptr
      && state.probe_remote_accum_uav != nullptr && state.probe_cb != nullptr
      && state.frame_index >= state.probe_remote_last_dispatch_frame + remote_interval) {
    bool remote_locked = false;
    if (state.extra_probe_valid[ridx] && state.probe_remote_anchor_valid) {
      const float cx = state.probe_front_centre[0] - state.probe_remote_anchor_cam[0];
      const float cy = state.probe_front_centre[1] - state.probe_remote_anchor_cam[1];
      const float cz = state.probe_front_centre[2] - state.probe_remote_anchor_cam[2];
      const float rx = state.extra_probe_centres[ridx][0] - state.probe_front_centre[0];
      const float ry = state.extra_probe_centres[ridx][1] - state.probe_front_centre[1];
      const float rz = state.extra_probe_centres[ridx][2] - state.probe_front_centre[2];
      const bool cam_near_anchor = (cx * cx + cy * cy + cz * cz) <= 36.f;     // <= 6 m
      const bool remote_in_range = (rx * rx + ry * ry + rz * rz) <= 9216.f;   // <= 96 m
      remote_locked = cam_near_anchor && remote_in_range;
    }
    if (!remote_locked) {
      const uint32_t prev_slot = 1u - state.probe_remote_staging_idx;
      if (state.probe_remote_staging_pending[prev_slot] && state.probe_remote_staging[prev_slot] != nullptr) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(context->Map(state.probe_remote_staging[prev_slot], 0u, D3D11_MAP_READ,
                                   D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
          const auto* words = static_cast<const uint32_t*>(mapped.pData);
          const int32_t sum_x = static_cast<int32_t>(words[0]);
          const int32_t sum_y = static_cast<int32_t>(words[1]);
          const int32_t sum_z = static_cast<int32_t>(words[2]);
          const uint32_t count = words[3];
          context->Unmap(state.probe_remote_staging[prev_slot], 0u);
          state.probe_remote_staging_pending[prev_slot] = false;
          if (count >= 32u) {
            const float denom = static_cast<float>(count) * 16.f;
            const std::array<float, 3> remote_pos = {static_cast<float>(sum_x) / denom,
                                                     static_cast<float>(sum_y) / denom + 1.5f,
                                                     static_cast<float>(sum_z) / denom};
            const float fx = remote_pos[0] - state.probe_front_centre[0];
            const float fy = remote_pos[1] - state.probe_front_centre[1];
            const float fz = remote_pos[2] - state.probe_front_centre[2];
            const bool far_from_front = (fx * fx + fy * fy + fz * fz) > 64.f;
            bool far_from_remote = true;
            if (state.extra_probe_valid[ridx]) {
              const float rx = remote_pos[0] - state.extra_probe_centres[ridx][0];
              const float ry = remote_pos[1] - state.extra_probe_centres[ridx][1];
              const float rz = remote_pos[2] - state.extra_probe_centres[ridx][2];
              far_from_remote = (rx * rx + ry * ry + rz * rz) > 16.f;
            }
            if (far_from_front && far_from_remote && !state.probe_fill_is_remote) {
              state.probe_remote_pending_centre = remote_pos;
              state.probe_remote_pending = true;
            }
          }
        }
      }
      if (!state.probe_fill_is_remote) {
        const UINT zero_uint[4] = {0u, 0u, 0u, 0u};
        context->ClearUnorderedAccessViewUint(state.probe_remote_accum_uav, zero_uint);
        context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_remote_accum_uav, nullptr);
        ID3D11ShaderResourceView* const remote_views[2] = {
            lod_target->srv, forward_filter ? g_forward.frr_scratch.srv : frr_target->srv};
        context->CSSetShaderResources(0u, 2u, remote_views);
        ID3D11Buffer* scene_cb = state.sky_scene_cb[state.sky_scene_cb_index];
        ID3D11Buffer* probe_cb = state.probe_cb;
        context->CSSetConstantBuffers(0u, 1u, &scene_cb);
        context->CSSetConstantBuffers(9u, 1u, &probe_cb);
        context->CSSetShader(state.probe_remote_target_cs, nullptr, 0u);
        context->Dispatch(CeilDiv(CeilDiv(internal_w, 8u), 8u), CeilDiv(CeilDiv(internal_h, 8u), 8u), 1u);
        const uint32_t cur_slot = state.probe_remote_staging_idx;
        if (state.probe_remote_staging[cur_slot] != nullptr) {
          context->CopyResource(state.probe_remote_staging[cur_slot], state.probe_remote_accum);
          state.probe_remote_staging_pending[cur_slot] = true;
          state.probe_remote_staging_idx = prev_slot;
        }
        state.probe_remote_last_dispatch_frame = state.frame_index;
      }
    }
  }
  if (allow_temporal) {
    const uint64_t history_frame = is_glass ? g_forward.glass_history_frame : g_forward.char_history_frame;
    const bool history_valid = history_frame != std::numeric_limits<uint64_t>::max()
        && history_frame + 1u == forward_frame;
    pass.flags[2] = history_valid ? 1u : 0u;
    UploadPassConstants(context, pass);
    context->CSSetUnorderedAccessViews(0u, 2u, kNullUavs, nullptr);
    ID3D11ShaderResourceView* const temporal_views[6] = {frr_target->srv, history_target->srv, lod_target->srv,
                                                         state.last_depth_srv, depth_history_target->srv,
                                                         state.last_motion_srv};
    context->CSSetShaderResources(0u, 6u, temporal_views);
    ID3D11UnorderedAccessView* const temporal_uavs[2] = {g_forward.frr_scratch.uav,
                                                         g_forward.frr_depth_scratch.uav};
    context->CSSetUnorderedAccessViews(0u, 2u, temporal_uavs, nullptr);
    ID3D11SamplerState* const temporal_samplers[2] = {state.point_sampler, state.linear_sampler};
    context->CSSetSamplers(0u, 2u, temporal_samplers);
    context->CSSetShader(state.forward_temporal_cs, nullptr, 0u);
    context->Dispatch(CeilDiv(internal_w, 8u), CeilDiv(internal_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 2u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 6u, kNullSrvs);
    context->CopyResource(frr_target->texture, g_forward.frr_scratch.texture);
    context->CopyResource(history_target->texture, g_forward.frr_scratch.texture);
    context->CopyResource(depth_history_target->texture, g_forward.frr_depth_scratch.texture);
    if (is_glass) {
      g_forward.glass_history_frame = forward_frame;
    } else {
      g_forward.char_history_frame = forward_frame;
    }
  }
  PassEnd(context, profiler::WrvGpuRow::FORWARD_TRACE);
  context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
  context->CSSetShaderResources(0u, 4u, kNullSrvs);
  context->CSSetShaderResources(10u, 6u, kNullSrvs);
  context->CSSetShaderResources(16u, 3u, kNullSrvs);
  saved_compute.Restore(context);
  if (state.last_scene_refl_cb_valid) {
    upload_scene_refl_cb(state.last_scene_refl_cb, 0u);
  }

  PassBegin(context, profiler::WrvGpuRow::FORWARD_REPLAY);
  RunForwardReplayResolvePass(context, is_glass, depth_inverted);
  PassEnd(context, profiler::WrvGpuRow::FORWARD_REPLAY);
}

// M4.2b/c: traces this frame's captured opaque character/metal draws with the shared SSSR + probe + world-cache
// pipeline and runs the pure-D3D11 (FRR_char - cube) delta replay into the opaque draws' RT0. Runs in RunLightingPasses
// before the lighting draw reads RT0, while the retained lighting inputs and the scene-constant copy are still current.
inline void RunForwardReflections(ID3D11DeviceContext* context) { RunForwardReplayPipeline(context, false); }

// M4.2c: captures blended glass draws in the game pass and runs the same Pass-0/Pass-1 delta replay at the start of
// OnSceneColourCapture before the tonemap draw reads t0, giving full-res same-frame glass reflections.
inline void RunForwardGlassReflections(ID3D11DeviceContext* context) { RunForwardReplayPipeline(context, true); }

inline void RunLightingPasses(reshade::api::command_list* cmd_list, ID3D11DeviceContext* context,
                              uint32_t ps_hash) {
  WrvBackendState& state = g_backend;
  const SpikeScope lighting_scope(&state.spike_frame.lighting_us);
  // Nothing is bound for the secondary reflective-surface draw until this run reaches its final binds.
  state.secondary_lighting.valid = false;
  if (!IsSupportedLightingHash(g_game_profile, ps_hash) || state.radiance_tex == nullptr
      || state.albedo_tex == nullptr) {
    // Nothing ran and nothing is bound: the lighting shader must see the same zeros the reports print.
    WriteFlag(g_flag_targets.enabled, 0.f);
    WriteFlag(g_flag_targets.debug_bound, 0.f);
    WriteFlag(g_flag_targets.gi_bound, 0.f);
    WriteFlag(g_flag_targets.fill_replace, 0.f);
    WriteFlag(g_flag_targets.char_ambient_replace, 0.f);
    WriteFlag(g_flag_targets.ao_bound, 0.f);
    WriteFlag(g_flag_targets.char_ao, 0.f);
    WriteFlag(g_flag_targets.ao_mode, 0.f);
    WriteFlag(g_flag_targets.spec_bound, 0.f);
    WriteFlag(g_flag_targets.water_bound, 0.f);
    state.refl_bound_frame = false;
    state.temporal_block = 0u;
    UnbindGi(context);
    UnbindDebug(context);
    UnbindSpec(context);
    return;
  }
  // Drop last frame's consumer bindings before anything (raw targets, chains, resize) can be released this frame.
  UnbindGi(context);
  UnbindDebug(context);
  UnbindSpec(context);

  const uint32_t depth_register = g_lighting_depth_register.load(std::memory_order_relaxed);
  const bool depth_register_valid = depth_register != std::numeric_limits<uint32_t>::max();
  auto fetch = [context](uint32_t reg) -> ID3D11ShaderResourceView* {
    ID3D11ShaderResourceView* view = nullptr;
    context->PSGetShaderResources(reg, 1u, &view);
    return view;
  };
  // Each profile's lighting pixel shader binds the shared inputs at different registers; the fetch below is the only
  // place those game-specific slots are spelled out.
  WrvLightingInputs inputs = {};
  inputs.color = fetch(0u);
  inputs.mrt0 = fetch(1u);
  inputs.mrt1 = fetch(2u);
  inputs.depth = depth_register_valid ? fetch(depth_register) : nullptr;
  inputs.lamps = fetch(11u);
  inputs.lamp_tiles = fetch(12u);
  // M2.8b: the environment cube is the sky's fallback until the screen has taught the capture that direction. It is
  // optional, so every profile fetches the same register and a missing cube only disables the fallback.
  inputs.env_cube = fetch(17u);
  context->PSGetConstantBuffers(falcom_world::contract::kSceneCbSlot, 1u, &inputs.scene_cb);
  switch (g_game_profile) {
    case WrvGameProfile::Kai:
      inputs.deferred = fetch(5u);
      inputs.csm = fetch(16u);
      break;
    case WrvGameProfile::Sora1st:
      inputs.mrt2 = fetch(3u);
      inputs.deferred = fetch(6u);
      inputs.shadow = fetch(9u);
      break;
    case WrvGameProfile::Sora2nd:
      inputs.mrt2 = fetch(3u);
      inputs.deferred = fetch(6u);
      inputs.shadow = fetch(7u);
      break;
    default:
      break;
  }

  const auto release_inputs = [](WrvLightingInputs& views) {
    for (ID3D11ShaderResourceView* view : {views.color, views.mrt0, views.mrt1, views.mrt2, views.depth, views.deferred,
                                           views.shadow, views.lamps, views.lamp_tiles, views.csm, views.env_cube}) {
      if (view != nullptr) view->Release();
    }
    if (views.scene_cb != nullptr) views.scene_cb->Release();
  };

  std::string missing;
  const auto require = [&missing](ID3D11ShaderResourceView* view, const char* name) {
    if (view != nullptr) return;
    if (!missing.empty()) missing += ',';
    missing += name;
  };
  require(inputs.color, "color");
  require(inputs.mrt0, "mrt0");
  require(inputs.mrt1, "mrt1");
  require(inputs.depth, "depth");
  require(inputs.lamps, "lamps");
  require(inputs.lamp_tiles, "tiles");
  switch (g_game_profile) {
    case WrvGameProfile::Kai:
      require(inputs.deferred, "deferred");
      require(inputs.csm, "csm");
      break;
    case WrvGameProfile::Sora1st:
    case WrvGameProfile::Sora2nd:
      require(inputs.mrt2, "mrt2");
      require(inputs.deferred, "deferred");
      require(inputs.shadow, "shadow");
      break;
    default:
      break;
  }
  if (missing.empty() && inputs.scene_cb == nullptr) missing = "scene_cb";
  if (!missing.empty()) {
    const std::string status = std::format("lighting_inputs_incomplete:{}", missing);
    if (state.backend_status != status) g_log_ring.Push(state.frame_index, "wrv", status);
    state.backend_reason = WrvReasonCode::LIGHTING_INPUTS_INCOMPLETE;
    state.backend_status = status;
    // Nothing was bound, so the shader must not be told otherwise, and the report must not keep a verdict either.
    WriteFlag(g_flag_targets.enabled, 0.f);
    WriteFlag(g_flag_targets.debug_bound, 0.f);
    WriteFlag(g_flag_targets.gi_bound, 0.f);
    WriteFlag(g_flag_targets.fill_replace, 0.f);
    WriteFlag(g_flag_targets.char_ambient_replace, 0.f);
    WriteFlag(g_flag_targets.ao_bound, 0.f);
    WriteFlag(g_flag_targets.char_ao, 0.f);
    WriteFlag(g_flag_targets.ao_mode, 0.f);
    WriteFlag(g_flag_targets.spec_bound, 0.f);
    WriteFlag(g_flag_targets.water_bound, 0.f);
    state.refl_bound_frame = false;
    state.temporal_block = 0u;
    // No chain ran this frame, so the report must not keep last frame's verdict.
    state.gi_temporal_active = false;
    state.ao_temporal_active = false;
    state.refl_temporal_active = false;
    UnbindDebug(context);
    UnbindSpec(context);
    release_inputs(inputs);
    return;
  }
  state.backend_reason = WrvReasonCode::NONE;
  // A failed debug-target allocation must keep naming its stage; otherwise this frame overwrites the status with "ok"
  // and a black debug view reports healthy. EnsureDebugTarget clears the flag once the view returns to Off.
  if (!state.debug_target_failed) state.backend_status = "ok";

  // The temporal provider is the add-on's only view onto RTV4, the loading/resize guards and Sora 2nd's path-traced
  // reflection state, so it runs before any chain decides whether it needs to run this frame.
  reshade::api::device* rx_device = cmd_list != nullptr ? cmd_list->get_device() : nullptr;
  WrvTemporalInputs temporal = {};
  if (g_temporal_provider != nullptr && rx_device != nullptr) temporal = g_temporal_provider(rx_device);
  const bool motion_ok = temporal.motion.handle != 0u && !temporal.guard && temporal.frame != 0u;
  state.temporal_block =
      temporal.motion.handle == 0u ? 1u : (temporal.guard ? 2u : (temporal.frame == 0u ? 3u : 0u));

  const auto retain_forward_input = [&state](ID3D11ShaderResourceView** slot, ID3D11ShaderResourceView* view) {
    if (*slot == view) return;
    if (view != nullptr) view->AddRef();
    if (*slot != nullptr) (*slot)->Release();
    *slot = view;
  };
  retain_forward_input(&state.last_depth_srv, inputs.depth);
  retain_forward_input(&state.last_mrt0_srv, inputs.mrt0);
  retain_forward_input(&state.last_motion_srv, NativeView(temporal.motion));
  retain_forward_input(&state.last_env_cube_srv, inputs.env_cube);

  SampleLampBuffer(context);
  UploadLampTable(context);
  UploadClipmapConstants(context);

  const uint32_t debug_view = RequestedDebugView();
  // M3.24e/M3.24k: Water Source and Water SSR Reject only repaint the water trace's own output, so the lighting output
  // stays untouched for them: the full-screen debug pass and the t53 debug binding and flags all stay off, exactly as with
  // view 0.
  const bool screen_debug_view = debug_view != 0u
      && debug_view != static_cast<uint32_t>(WrvDebugView::WATER_SOURCE)
      && debug_view != static_cast<uint32_t>(WrvDebugView::WATER_SSR_REJECT);
  const bool view_gi = debug_view == static_cast<uint32_t>(WrvDebugView::DIFFUSE_GI_RAW)
                       || debug_view == static_cast<uint32_t>(WrvDebugView::DIFFUSE_GI_DENOISED);
  const bool view_ao = debug_view == static_cast<uint32_t>(WrvDebugView::AO_DENOISED)
                       || debug_view == static_cast<uint32_t>(WrvDebugView::SKY_VISIBILITY);
  // M2.8b: the Sky Light view shows the trace's own openness, so it needs the trace even with the GI consumer off.
  const bool view_sky = debug_view == static_cast<uint32_t>(WrvDebugView::SKY_LIGHT);
  // A debug view forces its chain to run even while the consumer is toggled off, so views 7..14 always have data.
  const bool need_gi = GiActive() || view_gi || view_sky;
  const bool need_ao = AoActive() || view_ao;
  // M3.1: Sora 2nd's path-traced reflection replaces the game's cube and the WRV result, so WRV reflections are neither
  // dispatched nor bound while it is active.
  const bool pt_refl_active = g_game_profile == WrvGameProfile::Sora2nd && temporal.pt_refl_active;
  const bool forward_refl_needed = WrvForwardMode() != 0u && !falcom_world::pt::PtRequested();
  const bool view_refl = debug_view == static_cast<uint32_t>(WrvDebugView::REFLECTION_GUIDE)
      || debug_view == static_cast<uint32_t>(WrvDebugView::REFLECTION_TRACE_RAW)
      || debug_view == static_cast<uint32_t>(WrvDebugView::REFLECTION_FINAL)
      || debug_view == static_cast<uint32_t>(WrvDebugView::SSR_CONFIDENCE)
      || debug_view == static_cast<uint32_t>(WrvDebugView::REFLECTION_SOURCE)
      || debug_view == static_cast<uint32_t>(WrvDebugView::WATER_REFLECTION)
      || debug_view == static_cast<uint32_t>(WrvDebugView::REFLECTION_CACHE);
  const bool need_refl = !pt_refl_active && (ReflectionsActive() || view_refl);
  // Every GI row runs the Order-1 SH chain; AO keeps its own slim chain.
  // Toggling a consumer off releases its chain on that lighting draw, so the report drops back to 0 ms and 0 MB. The
  // t51/t52/t53 bindings were already dropped above; the chains are re-created lazily when the consumer returns.
  if (!need_ao) {
    if (state.ao_history[0].texture != nullptr) {
      ReleaseAoChain(state);
    }
  }
  if (!need_gi) {
    ReleaseShChain(state);
  }
  if (!need_refl) {
    if (state.refl_guide_tex != nullptr) ReleaseReflectionChain(state);
  }
  // M3.3: the ping-ponged scene-constant copy is shared by the sky capture and the DNSR hit-distance reprojection. It is
  // released only when neither consumer remains, so Sky Lighting off no longer takes it from reflections.
  if (!need_gi && !need_refl && !forward_refl_needed) ReleaseSceneCbCopy(state);
  // M2.8b: turning Sky Lighting off clears the remembered sky on the same draw. The capture itself runs later, at the
  // tonemap, so releasing here cannot race it.
  if (g_sky_light < 0.5f) ReleaseSkyTargets(state);
  // Keeps this lighting draw's scene constants for the M2.8b sky capture, the M3.3 DNSR temporal pass's hit-distance
  // reprojection and the M3.13 world-cache capture. The game may rewrite its own buffer before the tonemap draws, and
  // only some capture paths publish a CBV, so a capture reads this WRV-owned copy instead. M3.3 ping-pongs two copies
  // and swaps before this frame's write, so the other slot always holds the previous frame's constants for the DNSR
  // temporal pass.
  const bool scene_cb_needed = (GiActive() && g_sky_light >= 0.5f)
      || (ReflectionsActive() && g_refl_ssr >= 0.5f && g_refl_hit_reprojection >= 0.5f && !pt_refl_active)
      || (ReflectionsActive() && g_refl_cache >= 0.5f && !pt_refl_active)
      || forward_refl_needed;
  if (scene_cb_needed) {
    D3D11_BUFFER_DESC scene_desc = {};
    inputs.scene_cb->GetDesc(&scene_desc);
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    if (device != nullptr && state.sky_scene_cb_bytes != scene_desc.ByteWidth) {
      for (auto*& slot : state.sky_scene_cb) ReleaseCom(slot);
      state.sky_scene_cb_frame.fill(std::numeric_limits<uint64_t>::max());
      state.sky_scene_copied_frame = std::numeric_limits<uint64_t>::max();
      const D3D11_BUFFER_DESC desc = {
          .ByteWidth = scene_desc.ByteWidth,
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
      };
      const bool created = SUCCEEDED(device->CreateBuffer(&desc, nullptr, &state.sky_scene_cb[0]))
          && SUCCEEDED(device->CreateBuffer(&desc, nullptr, &state.sky_scene_cb[1]));
      if (created) {
        state.sky_scene_cb_bytes = scene_desc.ByteWidth;
      } else {
        for (auto*& slot : state.sky_scene_cb) ReleaseCom(slot);
        state.sky_scene_cb_bytes = 0u;
      }
    }
    if (device != nullptr) device->Release();
    if (state.sky_scene_cb_bytes == scene_desc.ByteWidth && state.sky_scene_cb[0] != nullptr
        && state.sky_scene_cb[1] != nullptr) {
      if (state.sky_scene_copied_frame != state.frame_index) {
        state.sky_scene_cb_index ^= 1u;
      }
      ID3D11Buffer* scene_copy = state.sky_scene_cb[state.sky_scene_cb_index];
      profiler::Begin(context, profiler::WrvGpuRow::COPY_SCENE_CB);
      context->CopyResource(scene_copy, inputs.scene_cb);
      profiler::End(context, profiler::WrvGpuRow::COPY_SCENE_CB);
      state.sky_scene_cb_frame[state.sky_scene_cb_index] = state.frame_index;
      state.sky_scene_copied_frame = state.frame_index;
    } else {
      state.sky_scene_copied_frame = std::numeric_limits<uint64_t>::max();
    }
  }
  // Cleared unconditionally: the nested guards below may skip a chain (raw targets missing, no device, chain not ready),
  // so leaving these to the `!need_*` case lets a stale true survive a frame where nothing ran.
  state.gi_temporal_active = false;
  state.ao_temporal_active = false;
  state.refl_temporal_active = false;
  state.refl_ssr_active = false;
  state.isfast_noise_bound = false;
  if (need_ao) {
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    const bool raw_ready = device != nullptr && EnsureRawTargets(device, context);
    if (device != nullptr) device->Release();
    if (!raw_ready) {
      // Without the raw AO target the AO consumer stays unbound this frame.
      WriteFlag(g_flag_targets.ao_bound, 0.f);
      WriteFlag(g_flag_targets.char_ao, 0.f);
    }
  } else {
    // AO off while the tier stays active: nothing will read the raw cone output any more.
    ReleaseRawTargets(state);
  }

  const uint32_t gi_divisor = WrvGiDivisor();
  const uint32_t ao_divisor = WrvAoDivisor();
  const uint32_t refl_divisor = WrvReflectionDivisor();

  bool gi_ready = false;
  bool ao_ready = false;
  bool refl_ready = false;
  ID3D11ShaderResourceView* gi_view = nullptr;
  ID3D11ShaderResourceView* ao_view = nullptr;
  ID3D11ShaderResourceView* refl_view = nullptr;

  SavedComputeState saved_compute;
  saved_compute.Save(context);
  RunVoxelPasses(context, inputs, static_cast<uint32_t>(g_game_profile) - 1u);
  if (need_ao) {
    ID3D11ShaderResourceView* ao_isfast =
        (g_ao_isfast >= 0.5f && temporal.isfast_noise.handle != 0u) ? NativeView(temporal.isfast_noise) : nullptr;
    PassBegin(context, profiler::WrvGpuRow::DIFFUSE_AO);
    RunDiffuseAoPass(context, inputs, RequestedQuality(g_ao_quality), ao_divisor, ao_isfast);
    PassEnd(context, profiler::WrvGpuRow::DIFFUSE_AO);
  }

  ID3D11ShaderResourceView* gi_raw_view = nullptr;
  ID3D11ShaderResourceView* ao_raw_view = (need_ao && state.raw_ao_srv != nullptr) ? state.raw_ao_srv : nullptr;
  if (need_ao && ao_raw_view != nullptr) {
    const bool ao_spatial = g_ao_denoise_spatial_enabled >= 0.5f;
    const uint32_t requested_iterations =
        static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_ao_svgf_iterations)), 0, 4));
    const uint32_t iterations = ao_spatial ? requested_iterations : 0u;
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    const bool chain_ready = device != nullptr && EnsureAoChain(device, context, ao_divisor, iterations);
    if (device != nullptr) device->Release();
    if (chain_ready) {
      ao_view = RunAoChain(context, inputs, temporal, motion_ok, ao_divisor, iterations);
      ao_ready = ao_view != nullptr;
      state.ao_temporal_active = ao_ready && motion_ok && state.ao_history_state.valid;
    }
  }

  if (need_gi) {
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    const bool luma_l1 = g_gi_sh_packing >= 0.5f;
    const bool temporal_on = g_gi_temporal >= 0.5f;
    const bool chain_ready = device != nullptr && EnsureShChain(device, gi_divisor, luma_l1, temporal_on);
    if (chain_ready) {
      // M2.8b: the sky capture targets live with the GI chain, and the openness target only while its view is selected.
      if (g_sky_light >= 0.5f) EnsureSkyTargets(device, context);
      EnsureSkyOpenTarget(device, view_sky);
    }
    if (device != nullptr) device->Release();
    if (chain_ready) {
      RunGiShChain(context, inputs, RequestedQuality(g_gi_quality), gi_divisor, luma_l1, temporal, motion_ok);
      gi_ready = state.sh_gi_out.srv != nullptr;
      gi_view = state.sh_gi_out.srv;
      // View 7 shows the trace mip's L0 coefficient; View 8 reads the fused full-resolution evaluation.
      gi_raw_view = state.sh_levels > 0u ? state.sh_pyramid[0].srv[state.sh_levels - 1u] : nullptr;
    }
  }

  if (g_refl_probe_global_t17 >= 0.5f && state.probe_to_cube_cs != nullptr && state.probe_front_valid) {
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    const uint32_t cube_res = std::min(state.probe_resolution, 256u);
    const bool cube_ready = device != nullptr && EnsureGlobalT17ProbeCube(device, cube_res);
    if (device != nullptr) device->Release();
    if (cube_ready) {
      WrvPassCb pass = {};
      pass.ao_params[0] = g_refl_probe_global_t17_strength;
      pass.ao_params[1] = std::max(g_refl_miss_strength, 0.5f);
      UploadPassConstants(context, pass);
      std::array<ID3D11ShaderResourceView*, 2> cube_srvs = {state.probe_colour_srv[0], state.sky_resolved.srv};
      context->CSSetConstantBuffers(12u, 1u, &state.pass_cb);
      context->CSSetShaderResources(0u, 2u, cube_srvs.data());
      context->CSSetSamplers(0u, 1u, &state.linear_sampler);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_global_cube_uav, nullptr);
      context->CSSetShader(state.probe_to_cube_cs, nullptr, 0u);
      context->Dispatch(CeilDiv(cube_res, 8u), CeilDiv(cube_res, 8u), kWrvFaceCount);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 2u, kNullSrvs);
      context->CSSetSamplers(0u, 1u, kNullSamplers);
      context->CSSetConstantBuffers(12u, 1u, kNullCbs);
      context->GenerateMips(state.probe_global_cube_srv);
    }
  } else {
    ReleaseGlobalT17ProbeCube(state);
  }

  if (need_refl) {
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    const bool chain_ready = device != nullptr && EnsureReflectionChain(device, context, refl_divisor);
    if (device != nullptr) device->Release();
    if (chain_ready) {
      refl_view = RunReflectionPasses(context, inputs, temporal, motion_ok, refl_divisor);
      refl_ready = refl_view != nullptr;
    }
  }

  // M4.2h: record whether the forward opaque target is the lighting draw's own PS t0 so the report can verify wiring.
  g_forward.rtv0_matches_lighting_t0 = false;
  if (g_forward.draw_count > 0u && g_forward.draws[0].rtv0 != nullptr) {
    ID3D11ShaderResourceView* lighting_t0 = nullptr;
    context->PSGetShaderResources(0u, 1u, &lighting_t0);
    ID3D11Resource* lighting_resource = nullptr;
    if (lighting_t0 != nullptr) {
      lighting_t0->GetResource(&lighting_resource);
      lighting_t0->Release();
    }
    ID3D11Resource* rtv0_resource = nullptr;
    g_forward.draws[0].rtv0->GetResource(&rtv0_resource);
    g_forward.rtv0_matches_lighting_t0 =
        lighting_resource != nullptr && rtv0_resource != nullptr && lighting_resource == rtv0_resource;
    if (lighting_resource != nullptr) lighting_resource->Release();
    if (rtv0_resource != nullptr) rtv0_resource->Release();
  }
  RunForwardReflections(context);
  // M4.2h: flush pre-lighting glass (Sora 1st) before the lighting draw reads t0; resetting glass_replay_frame still
  // lets post-lighting glass (Kai) run at OnSceneColourCapture.
  if (WrvForwardGlassOn() && g_forward.glass_draw_count > 0u) {
    g_forward.glass_flush_source = "lighting";
    g_forward.glass_flush_ps = 0u;
    RunForwardGlassReflections(context);
    g_forward.glass_replay_frame = std::numeric_limits<uint64_t>::max();
  }

  RunDebugPass(context, inputs, screen_debug_view ? debug_view : 0u, gi_raw_view, ao_raw_view,
               gi_ready ? gi_view : nullptr, ao_ready ? ao_view : nullptr, state.sky_open.srv,
               state.refl_guide_srv, state.refl_trace_srv, refl_ready ? refl_view : nullptr, state.refl_source.srv,
               state.water_refl.srv, state.refl_cache_debug.srv);
  // Restoring the game's compute bindings also unbinds debug_uav, which the debug texture is about to be bound as t53.
  saved_compute.Restore(context);

  ID3D11ShaderResourceView* null_view = nullptr;
  context->PSSetShaderResources(51u, 1u, gi_ready ? &gi_view : &null_view);
  state.t51_bound = gi_ready;
  // t53 multiplex: the debug view wins, then the denoised AO + sky pair, then null.
  const bool t53_debug = screen_debug_view && state.debug_srv != nullptr;
  ID3D11ShaderResourceView* t53_view = nullptr;
  if (t53_debug) {
    t53_view = state.debug_srv;
  } else if (ao_ready) {
    t53_view = ao_view;
  }
  // M2.8a: which view the AO chain returned, so the reflective-surface draw can resolve the same one from state later.
  const bool t53_ao = !t53_debug && ao_ready;
  uint32_t ao_source = 0u;
  if (t53_ao && ao_view != nullptr) {
    if (ao_view == state.ao_history[state.ao_history_index].srv) {
      ao_source = 1u;
    } else if (ao_view == state.ao_ping[0].srv) {
      ao_source = 2u;
    } else if (ao_view == state.ao_ping[1].srv) {
      ao_source = 3u;
    } else if (ao_view == state.ao_output.srv) {
      ao_source = 4u;
    }
  }
  context->PSSetShaderResources(53u, 1u, t53_view != nullptr ? &t53_view : &null_view);
  state.t53_bound = t53_view != nullptr;
  context->PSSetShaderResources(52u, 1u, refl_ready ? &refl_view : &null_view);
  state.t52_bound = refl_ready;
  state.refl_bound_frame = refl_ready;
  // Only a run that reached its final binds may be verified after the draw; every early return above bound nothing.
  state.lighting_passes_this_draw = true;
  // M2.8b: the sky capture at the tonemap requires the depth and colour of a lighting draw from this frame. A gap since
  // the previous lighting draw means the remembered sky belongs to another scene, so clear it before stamping this frame.
  if (state.sky_last_lighting_frame != std::numeric_limits<uint64_t>::max()
      && (state.frame_index < state.sky_last_lighting_frame
          || state.frame_index - state.sky_last_lighting_frame > kWrvSkyLoadingStaleFrames)) {
    ClearSkyTargets(state, context);
  }
  state.sky_last_lighting_frame = state.frame_index;

  WriteFlag(g_flag_targets.enabled, 1.f);
  WriteFlag(g_flag_targets.debug_view, static_cast<float>(debug_view));
  WriteFlag(g_flag_targets.debug_bound, (screen_debug_view && state.debug_srv != nullptr) ? 1.f : 0.f);
  WriteFlag(g_flag_targets.gi_bound, gi_ready ? 1.f : 0.f);
  WriteFlag(g_flag_targets.ao_bound, (ao_ready && !screen_debug_view) ? 1.f : 0.f);
  // M2.7d: characters take the t53 term only while Character AO is on with at least one of its two amounts. Both are
  // resolved into the AO pass above, so a zero strength writes a neutral raw target and must not be applied.
  const bool char_ao_active =
      g_char_ao >= 0.5f
      && ((g_char_macro_ao >= 0.5f && g_char_macro_ao_strength > 0.f)
          || (g_char_micro_ao >= 0.5f && g_char_micro_ao_strength > 0.f));
  WriteFlag(g_flag_targets.char_ao, (ao_ready && !screen_debug_view && char_ao_active) ? 1.f : 0.f);
  WriteFlag(g_flag_targets.ao_mode, ao_ready ? static_cast<float>(static_cast<uint32_t>(RequestedAoMode())) : 0.f);
  // M3.2: wrv_spec_bound tells the lighting shaders how much of the replacement is in t52: 1 = probe trace only, 2 = probe
  // trace plus WRV screen-space reflections (so the game's own SSR layer must not be added on top), 0 = vanilla.
  const float spec_bound_value = refl_ready ? (state.refl_ssr_active ? 2.f : 1.f) : 0.f;
  WriteFlag(g_flag_targets.spec_bound, spec_bound_value);
  WriteFlag(g_flag_targets.refl_intensity, g_refl_intensity);
  WriteFlag(g_flag_targets.gi_intensity, g_gi_intensity);
  WriteFlag(g_flag_targets.char_gi_strength, g_char_gi_strength);
  WriteFlag(g_flag_targets.char_ambient_replace, (gi_ready && g_char_ambient_replace >= 0.5f)
                                                    ? std::clamp(g_char_ambient_replace_strength, 0.f, 1.f)
                                                    : 0.f);
  WriteFlag(g_flag_targets.ao_strength, g_ao_strength);
  WriteFlag(g_flag_targets.ao_sky_weight, g_ao_sky_weight);
  WriteFlag(g_flag_targets.probe_replace, g_probe_replace);
  const float fill_replace = (gi_ready && g_shadow_fill >= 0.5f)
      ? std::clamp(g_shadow_fill_replace * g_probe_replace, 0.f, 1.f)
      : 0.f;
  WriteFlag(g_flag_targets.fill_replace, fill_replace);
  WriteFlag(g_flag_targets.max_reach, state.max_reach_m);
  WriteFlag(g_flag_targets.ao_foliage_value, g_ao_exclude_foliage >= 0.5f ? std::clamp(g_ao_foliage_value, 0.f, 1.f)
                                                                         : 1.f);

  // M2.8a: the reflective-surface pass reads the same consumers, but OnLightingDrawn drops them after this draw. Record
  // the bound views and the exact flag values it will zero, so OnSecondaryLightingDraw can replay them for that pass.
  state.secondary_lighting = {
      .frame = state.frame_index,
      .valid = true,
      .t51_gi = gi_ready,
      .t52_spec = refl_ready,
      .t53_debug = t53_debug,
      .t53_ao = t53_ao,
      .ao_source = ao_source,
      .ao_history_index = state.ao_history_index,
      .debug_bound = (screen_debug_view && state.debug_srv != nullptr) ? 1.f : 0.f,
      .gi_bound = gi_ready ? 1.f : 0.f,
      .spec_bound = spec_bound_value,
      .ao_bound = (ao_ready && !screen_debug_view) ? 1.f : 0.f,
      .fill_replace = fill_replace,
  };

  scene_dump::OnLighting(context, inputs.scene_cb, state.probe_cb, state.reflection_cb, state.clipmap_cb,
                         state.sky_resolved.texture,
                         inputs.env_cube != nullptr ? inputs.env_cube : state.refl_env_cube_srv, state.probe_tex[0],
                         state.probe_colour_tex[0], state.scene_color_tex, inputs.depth, inputs.mrt0, inputs.mrt1,
                         inputs.mrt2, state.probe_resolution, state.probe_range, state.probe_front_centre);

  release_inputs(inputs);
}

// Runs the WRV passes for the lighting draw itself. Binding inside the draw that reads t51/t53 makes the consumer views
// valid regardless of which module owns the replayed draw event, and it runs before addon.cpp pushes shader_injection, so
// the flags written here reach this draw.
inline void OnLightingDraw(reshade::api::command_list* cmd_list) {
  WrvBackendState& state = g_backend;
  const uint32_t tier = DesiredTier();
  ID3D11DeviceContext* context = cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr;
  const uint32_t ps_hash = cmd_list != nullptr
      ? renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader)
      : 0u;
  // The world and screen resources are created by earlier draws in ObserveWrvDraw; a frame whose first draws never
  // reached the backend has nothing to bind, and binding a released chain would hand the shader dead views.
  const bool resources_ready = state.tier == tier && state.albedo_tex != nullptr && state.radiance_tex != nullptr;
  if (context != nullptr && tier != 0u && resources_ready && IsSupportedLightingHash(g_game_profile, ps_hash)) {
    RunLightingPasses(cmd_list, context, ps_hash);
    return;
  }
  WriteFlag(g_flag_targets.enabled, 0.f);
  WriteFlag(g_flag_targets.debug_bound, 0.f);
  WriteFlag(g_flag_targets.gi_bound, 0.f);
  WriteFlag(g_flag_targets.fill_replace, 0.f);
  WriteFlag(g_flag_targets.char_ambient_replace, 0.f);
  WriteFlag(g_flag_targets.ao_bound, 0.f);
  WriteFlag(g_flag_targets.char_ao, 0.f);
  WriteFlag(g_flag_targets.ao_mode, 0.f);
  WriteFlag(g_flag_targets.spec_bound, 0.f);
  WriteFlag(g_flag_targets.water_bound, 0.f);
  // No run this frame, so the reflective-surface pass must not replay the previous frame's consumers.
  state.refl_bound_frame = false;
  state.secondary_lighting.valid = false;
}

// Runs after the lighting draw. Verifies that the views the shader could read match the flags it was given, then drops
// the consumer bindings: the chains they point at may be released before the next lighting draw.
inline void OnLightingDrawn(reshade::api::command_list* cmd_list) {
  WrvBackendState& state = g_backend;
  ID3D11DeviceContext* context = cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr;
  if (state.lighting_passes_this_draw) {
    state.lighting_passes_this_draw = false;
    const bool expect_t51 = g_flag_targets.gi_bound != nullptr && *g_flag_targets.gi_bound > 0.5f;
    const bool expect_t53 = (g_flag_targets.debug_bound != nullptr && *g_flag_targets.debug_bound > 0.5f)
                            || (g_flag_targets.ao_bound != nullptr && *g_flag_targets.ao_bound > 0.5f);
    state.lighting_t51_expected = expect_t51 ? 1u : 0u;
    state.lighting_t53_expected = expect_t53 ? 1u : 0u;
    state.lighting_t51_actual = 0u;
    state.lighting_t53_actual = 0u;
    if (context != nullptr) {
      ID3D11ShaderResourceView* actual_t51 = nullptr;
      ID3D11ShaderResourceView* actual_t53 = nullptr;
      context->PSGetShaderResources(51u, 1u, &actual_t51);
      context->PSGetShaderResources(53u, 1u, &actual_t53);
      state.lighting_t51_actual = actual_t51 != nullptr ? 1u : 0u;
      state.lighting_t53_actual = actual_t53 != nullptr ? 1u : 0u;
      if (actual_t51 != nullptr) actual_t51->Release();
      if (actual_t53 != nullptr) actual_t53->Release();
    }
    const bool bind_matches = state.lighting_t51_actual == state.lighting_t51_expected
                              && state.lighting_t53_actual == state.lighting_t53_expected;
    state.lighting_bind_state = bind_matches ? 1u : 2u;
    // A mismatch means the shader read a neutral or wrong texture while its flags claimed that view existed; the report
    // names it instead of leaving the healthy "ok" that RunLightingPasses set before the draw.
    if (!bind_matches) state.backend_status = "lighting_bind_mismatch";
  }
  UnbindGi(context);
  UnbindDebug(context);
  UnbindSpec(context);
  WriteFlag(g_flag_targets.debug_bound, 0.f);
  WriteFlag(g_flag_targets.gi_bound, 0.f);
  WriteFlag(g_flag_targets.spec_bound, 0.f);
  WriteFlag(g_flag_targets.water_bound, 0.f);
  WriteFlag(g_flag_targets.fill_replace, 0.f);
  WriteFlag(g_flag_targets.char_ambient_replace, 0.f);
  WriteFlag(g_flag_targets.ao_bound, 0.f);
  WriteFlag(g_flag_targets.char_ao, 0.f);
}

// M2.8a: Kai's reflective-surface pass (0xDC173E86) reads the same t51/t53 consumers as the main lighting draw, so replay
// the record RunLightingPasses left and restore the consumer flags OnLightingDrawn zeroed. A stale record (another frame,
// WRV off, a released chain) binds nothing and writes zeros, which is what the shader's own gates expect.
inline void OnSecondaryLightingDraw(reshade::api::command_list* cmd_list) {
  WrvBackendState& state = g_backend;
  ID3D11DeviceContext* context = cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr;
  const WrvBackendState::SecondaryLightingBind& bind = state.secondary_lighting;
  const bool replay = context != nullptr && DesiredTier() != 0u && bind.valid && bind.frame == state.frame_index;
  ID3D11ShaderResourceView* t51_view = nullptr;
  if (replay && bind.t51_gi) {
    t51_view = state.sh_gi_out.srv;
  }
  ID3D11ShaderResourceView* t53_view = nullptr;
  if (replay && bind.t53_debug) {
    t53_view = state.debug_srv;
  } else if (replay && bind.t53_ao) {
    switch (bind.ao_source) {
      case 1u: t53_view = state.ao_history[bind.ao_history_index].srv; break;
      case 2u: t53_view = state.ao_ping[0].srv; break;
      case 3u: t53_view = state.ao_ping[1].srv; break;
      case 4u: t53_view = state.ao_output.srv; break;
    }
  }
  ID3D11ShaderResourceView* t52_view = nullptr;
  if (replay && bind.t52_spec && state.refl_history[state.refl_history_index].texture != nullptr) {
    t52_view = state.refl_history[state.refl_history_index].srv;
  }
  if (context != nullptr) {
    ID3D11ShaderResourceView* null_view = nullptr;
    context->PSSetShaderResources(51u, 1u, t51_view != nullptr ? &t51_view : &null_view);
    context->PSSetShaderResources(53u, 1u, t53_view != nullptr ? &t53_view : &null_view);
    context->PSSetShaderResources(52u, 1u, t52_view != nullptr ? &t52_view : &null_view);
    state.t51_bound = t51_view != nullptr;
    state.t53_bound = t53_view != nullptr;
    state.t52_bound = t52_view != nullptr;
  }
  WriteFlag(g_flag_targets.gi_bound, t51_view != nullptr ? bind.gi_bound : 0.f);
  WriteFlag(g_flag_targets.fill_replace, t51_view != nullptr ? bind.fill_replace : 0.f);
  WriteFlag(g_flag_targets.debug_bound, (bind.t53_debug && t53_view != nullptr) ? bind.debug_bound : 0.f);
  WriteFlag(g_flag_targets.ao_bound, (bind.t53_ao && t53_view != nullptr) ? bind.ao_bound : 0.f);
  WriteFlag(g_flag_targets.spec_bound, t52_view != nullptr ? bind.spec_bound : 0.f);
}

// M3.6: records why the water hook did or did not bind. The first verdict of the frame is kept (water_reason starts as
// "none" and an "ok" can still be replaced by a failure), so a later water draw cannot hide the one that failed.
inline void SetWaterReason(WrvBackendState& state, std::string reason) {
  if (state.water_reason == "none" || (state.water_reason == "ok" && reason != "ok")) {
    state.water_reason = std::move(reason);
  }
}

// M3.4: whether the water trace can run at a water SSR draw this frame. The add-on serves the water SSR tree files only
// while this is true, so a frame without a traceable depth or a built chain keeps the game's bytecode instead of a file
// whose march gate expects a t52 binding. OnWaterSsrDraw and the add-on's SSR replacement gates both read it.
inline bool WaterTraceReady() {
  WrvBackendState& state = g_backend;
  if (DesiredTier() == 0u || !ReflectionsActive() || g_refl_apply_water < 0.5f) {
    SetWaterReason(state, "disabled");
    return false;
  }
  if (state.water_trace_cs == nullptr || state.reflection_cb == nullptr || state.hiz_levels == 0u
      || state.hiz_srv == nullptr) {
    SetWaterReason(state, "chain_missing");
    return false;
  }
  // The shared pyramid is rebuilt at the lighting draw, which runs after this draw. A trace-size or trace-resolution
  // change therefore skips the water trace until that rebuild instead of pairing a new depth with an old chain. The water
  // target itself follows the water layer and is created on the first water draw of a new layer size.
  const uint32_t divisor = std::max(1u, WrvReflectionDivisor());
  const uint32_t want_w = std::max(1u, CeilDiv(state.screen_w, divisor));
  const uint32_t want_h = std::max(1u, CeilDiv(state.screen_h, divisor));
  if (state.refl_w != want_w || state.refl_h != want_h) {
    SetWaterReason(state,
                   std::format("trace_size refl={}x{} want={}x{}", state.refl_w, state.refl_h, want_w, want_h));
    return false;
  }
  return true;
}

// M3.4 water reflections. Runs at a game water SSR draw's on_draw with that draw's own depth and mrt layer, builds the
// depth pyramid from that depth, dispatches wrv_water_trace at the layer's own resolution and binds the result at t52 for
// the draw. `hook` names the game entry point in the report. The caller's on_drawn clears the binding (OnWaterSsrDrawn).
// Water's miss order is SSR, then the probe trace, then the remembered sky, then the environment cube the lighting chain
// cached, so the cube is only ever the last fallback. M3.24n: `game_colour_view` is the water SSR draw's own scene colour
// (Kai); when bound and selected by Water Colour Source it replaces the scene copy/radiance for current-frame hits.
inline bool OnWaterSsrDraw(reshade::api::command_list* cmd_list, reshade::api::resource_view depth_view,
                           reshade::api::resource_view mrt0_view, reshade::api::resource_view mrt1_view,
                           reshade::api::resource_view game_colour_view, const char* hook) {
  WrvBackendState& state = g_backend;
  WriteFlag(g_flag_targets.water_bound, 0.f);
  state.water_refl_active = false;
  ID3D11DeviceContext* context = cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr;
  if (!WaterTraceReady()) return false;
  if (context == nullptr) {
    SetWaterReason(state, "no_context");
    return false;
  }
  ID3D11ShaderResourceView* depth = NativeView(depth_view);
  ID3D11ShaderResourceView* mrt0 = NativeView(mrt0_view);
  if (depth == nullptr || mrt0 == nullptr) {
    SetWaterReason(state, "no_depth_or_mrt0");
    return false;
  }
  // M3.4/M3.7: the pyramid, the reconstruction and the result are built at the water layer's own size (Kai's layer is
  // half the screen), so a layer larger than the screen is the only mismatch that skips the trace.
  ID3D11Resource* depth_resource = nullptr;
  depth->GetResource(&depth_resource);
  if (depth_resource == nullptr) {
    SetWaterReason(state, "depth_resource");
    return false;
  }
  D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  depth_resource->GetType(&dimension);
  D3D11_TEXTURE2D_DESC depth_desc = {};
  if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    static_cast<ID3D11Texture2D*>(depth_resource)->GetDesc(&depth_desc);
  }
  depth_resource->Release();
  if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    SetWaterReason(state, "depth_not_tex2d");
    return false;
  }
  if (depth_desc.Width == 0u || depth_desc.Height == 0u || depth_desc.Width > state.screen_w
      || depth_desc.Height > state.screen_h) {
    SetWaterReason(state, std::format("depth_size {}x{} max={}x{}", depth_desc.Width, depth_desc.Height,
                                      state.screen_w, state.screen_h));
    return false;
  }
  // The water target follows the layer so the trace writes one texel per water pixel and the SSR shaders' UV sample lands
  // on it. Recreated when the layer size changes and released with the rest of the chain.
  if (state.water_refl.texture == nullptr || state.water_w != depth_desc.Width || state.water_h != depth_desc.Height) {
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    WrvBackendState::WrvScreenTexture water = {};
    WrvBackendState::WrvScreenTexture source = {};
    std::array<WrvBackendState::WrvScreenTexture, 2> temporal = {};
    std::array<WrvBackendState::WrvScreenTexture, 2> linear_depth = {};
    WrvBackendState::WrvPyramid fill = {};
    ID3D11ShaderResourceView* fill_srv = nullptr;
    const uint32_t fill_levels =
        std::clamp(1u + std::bit_width(std::max(depth_desc.Width, depth_desc.Height) - 1u), 1u, kWrvPyramidMaxLevels);
    const bool water_created = device != nullptr
        && CreateWrvScreenTexture(device, depth_desc.Width, depth_desc.Height, DXGI_FORMAT_R16G16B16A16_FLOAT, water)
        && CreateWrvScreenTexture(device, depth_desc.Width, depth_desc.Height, DXGI_FORMAT_R8G8B8A8_UNORM, source)
        && CreateWrvScreenTexture(device, depth_desc.Width, depth_desc.Height, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                  temporal[0])
        && CreateWrvScreenTexture(device, depth_desc.Width, depth_desc.Height, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                  temporal[1])
        && CreateWrvScreenTexture(device, depth_desc.Width, depth_desc.Height, DXGI_FORMAT_R32_FLOAT, linear_depth[0])
        && CreateWrvScreenTexture(device, depth_desc.Width, depth_desc.Height, DXGI_FORMAT_R32_FLOAT, linear_depth[1]);
    // The fill pyramid is optional like the surface one: its failure leaves water on the Miss Fallback but keeps the trace.
    bool fill_created = water_created
        && CreatePyramid(device, depth_desc.Width, depth_desc.Height, fill_levels, DXGI_FORMAT_R16G16B16A16_FLOAT, fill)
        && SUCCEEDED(device->CreateShaderResourceView(fill.texture, nullptr, &fill_srv));
    if (device != nullptr) {
      device->Release();
    }
    if (!water_created) {
      ReleaseWrvScreenTexture(water);
      ReleaseWrvScreenTexture(source);
      for (auto& slot : temporal) ReleaseWrvScreenTexture(slot);
      for (auto& slot : linear_depth) ReleaseWrvScreenTexture(slot);
      ReleasePyramid(fill);
      ReleaseCom(fill_srv);
      SetWaterReason(state, "water_target");
      return false;
    }
    if (!fill_created) {
      ReleasePyramid(fill);
      ReleaseCom(fill_srv);
    }
    ReleaseWrvScreenTexture(state.water_refl);
    ReleaseWrvScreenTexture(state.water_source);
    for (auto& slot : state.water_temporal) ReleaseWrvScreenTexture(slot);
    for (auto& slot : state.water_linear_depth) ReleaseWrvScreenTexture(slot);
    state.water_temporal_index = 0u;
    state.water_temporal_state = {};
    state.water_temporal_history_valid = false;
    ReleasePyramid(state.water_fill);
    ReleaseCom(state.water_fill_srv);
    state.vram_bytes = state.vram_bytes >= state.water_refl_bytes ? state.vram_bytes - state.water_refl_bytes : 0u;
    state.water_refl = water;
    state.water_source = source;
    state.water_temporal = temporal;
    state.water_linear_depth = linear_depth;
    state.water_fill = fill;
    state.water_fill_srv = fill_srv;
    state.water_fill_levels = fill_created ? fill_levels : 0u;
    state.water_w = depth_desc.Width;
    state.water_h = depth_desc.Height;
    // water_refl (8) + water_source (4) + the two temporal outputs (16) + the two linear-depth textures (8) per texel.
    state.water_refl_bytes = static_cast<uint64_t>(depth_desc.Width) * depth_desc.Height * (8u + 4u + 16u + 8u);
    if (fill_created) {
      state.water_refl_bytes += static_cast<uint64_t>(depth_desc.Width) * depth_desc.Height * 8u * 4u / 3u;
    }
    if (state.water_wave_normal.texture != nullptr) {
      state.water_refl_bytes += static_cast<uint64_t>(state.water_wave_w) * state.water_wave_h * 8u;
    }
    state.vram_bytes += state.water_refl_bytes;
    const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
    context->ClearUnorderedAccessViewFloat(state.water_refl.uav, zero);
    context->ClearUnorderedAccessViewFloat(state.water_source.uav, zero);
    for (const auto& slot : state.water_temporal) context->ClearUnorderedAccessViewFloat(slot.uav, zero);
    for (const auto& slot : state.water_linear_depth) context->ClearUnorderedAccessViewFloat(slot.uav, zero);
  }
  // The SSR draw's own scene constants: view/proj/projInv/viewProjInv end at c23.
  ID3D11Buffer* scene_cb = nullptr;
  context->PSGetConstantBuffers(0u, 1u, &scene_cb);
  if (scene_cb == nullptr) {
    SetWaterReason(state, "scene_cb_missing");
    return false;
  }
  D3D11_BUFFER_DESC scene_desc = {};
  scene_cb->GetDesc(&scene_desc);
  if (scene_desc.ByteWidth < 24u * 16u) {
    SetWaterReason(state, std::format("scene_cb_small {}", scene_desc.ByteWidth));
    scene_cb->Release();
    return false;
  }

  WrvTemporalInputs temporal = {};
  reshade::api::device* rx_device = cmd_list->get_device();
  if (g_temporal_provider != nullptr && rx_device != nullptr) temporal = g_temporal_provider(rx_device);
  const bool motion_ok = temporal.motion.handle != 0u && !temporal.guard && temporal.frame != 0u;
  const uint32_t debug_view = RequestedDebugView();
  const bool fill_debug_view = debug_view == static_cast<uint32_t>(WrvDebugView::WATER_SOURCE)
      || debug_view == static_cast<uint32_t>(WrvDebugView::WATER_SSR_REJECT);
  const uint32_t fill_mode = static_cast<uint32_t>(
      std::clamp<int>(static_cast<int>(std::lround(g_refl_water_occluded_fill)), 0, 2));

  const uint32_t colour_source =
      static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_refl_ssr_colour_source)), 0, 1));
  // M3.24n: Kai passes its water SSR draw's t0 (the game's pre-water scene colour) so water hits can take that current-frame
  // colour instead of the previous-frame scene copy, like the game's own SSR. Sora passes null and keeps the old path.
  const uint32_t water_colour_source =
      static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(g_refl_water_colour_source)), 0, 1));
  ID3D11ShaderResourceView* game_colour = NativeView(game_colour_view);
  const bool use_game_colour = game_colour != nullptr && water_colour_source == 1u;
  const bool scene_valid = colour_source == 0u && state.scene_color_srv != nullptr
      && state.scene_color_copied_frame + 1u == state.frame_index && motion_ok;
  const bool radiance_valid = colour_source != 0u && state.radiance_srv != nullptr;
  const bool ssr_ready = g_refl_ssr >= 0.5f && state.ssr_intersect_cs != nullptr
      && (use_game_colour || scene_valid || radiance_valid);
  // M3.24n: Kai only, matching the game's water SSR edge fade; Sora paths stay unchanged.
  const bool water_edge_fade = g_game_profile == WrvGameProfile::Kai && g_refl_water_edge_fade >= 0.5f;
  // M3.24o: Kai Game Pipeline jitters the water ray with our noise so the game's temporal blend averages it.
  const bool water_insert_game = g_game_profile == WrvGameProfile::Kai && g_refl_water_insert >= 0.5f;
  // M3.21: the same entry table the lighting trace reads, written by the write pass.
  const bool cache_bound = g_refl_cache >= 0.5f && state.refl_cache_srv != nullptr;
  // M3.24p: Kai's reissued Pass-1 wave normal is only read when this frame's reissue wrote it at the water layer's size.
  const bool water_waves_bound = g_game_profile == WrvGameProfile::Kai && g_refl_water_wave_strength > 0.f
      && state.water_wave_draws > 0u && state.water_wave_normal.srv != nullptr
      && state.water_wave_w == depth_desc.Width && state.water_wave_h == depth_desc.Height;

  WrvReflectionCb cb = {};
  // Both dim pairs are the water layer, because the trace dispatches one thread per layer pixel and the pyramid march
  // derives every mip size from these (never from the shared pyramid texture's own size).
  cb.dims[0] = depth_desc.Width;
  cb.dims[1] = depth_desc.Height;
  cb.dims[2] = depth_desc.Width;
  cb.dims[3] = depth_desc.Height;
  cb.flags[0] = static_cast<uint32_t>(g_game_profile) - 1u;
  cb.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  // The water trace runs at the layer size and keeps no history, so the divisor is 1 and its history flag is clear; the
  // M3.24m temporal pass uploads the same cb with that flag set when its previous draw is valid.
  cb.flags[2] = 1u;
  cb.flags[3] = 0u;
  FillReflectionSettings(cb);
  cb.cache[3] = water_waves_bound ? std::clamp(g_refl_water_wave_strength, 0.f, 1.f) : 0.f;
  cb.roughness[3] = (!fill_debug_view) ? std::clamp(g_refl_water_edge_feather, 0.f, 8.f) : 0.f;
  // M3.7 miss order: SSR, then the probe trace, then the remembered sky where it was captured, then the lighting draw's
  // environment cube. The user's Miss Fallback therefore stays as set while a cube is cached; without one the cb is
  // Sky-only and the shader tops a miss up with the raw sky. Face size and mip count always describe the lighting draw's
  // cube, because WrvReflectionHalfAngle derives the Falcom-matched angle and the VNDF alpha from them.
  cb.miss[2] = static_cast<float>(state.refl_env_face);
  cb.miss[3] = static_cast<float>(state.refl_env_levels);
  ID3D11ShaderResourceView* env_cube = state.refl_env_cube_srv;
  if (env_cube == nullptr || state.refl_env_face == 0u || state.refl_env_levels == 0u) {
    env_cube = nullptr;
    cb.miss[0] = 2.f;
  }
  cb.cache[0] = cache_bound ? 1.f : 0.f;
  cb.world_cache[0] = cache_bound ? state.refl_cache_entries : 0u;
  cb.world_cache[1] = static_cast<uint32_t>(state.frame_index);
  cb.ssr[0] = ssr_ready ? 1u : 0u;
  cb.ssr_flags[1] = state.hiz_levels;
  cb.ssr_flags[2] |= ((static_cast<uint32_t>(temporal.frame) & 0xFFFFFFu) << 8u)
      | (use_game_colour || colour_source != 0u ? 4u : (scene_valid ? 1u : 0u))
      | (temporal.isfast_noise.handle != 0u ? 2u : 0u)
      | (water_edge_fade ? 16u : 0u)
      | (water_insert_game ? 32u : 0u);
  cb.ssr_flags[3] = 0u;

  SavedComputeState saved_compute;
  saved_compute.Save(context);
  UploadClipmapConstants(context);
  WrvPassCb pass = {};
  pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  // M3.24e: the water trace reads the selected debug view from b12 to paint Water Source; no other view changes its output.
  pass.flags[0] = debug_view;
  UploadPassConstants(context, pass);
  BindComputeConstants(context, scene_cb);
  ID3D11Buffer* reflection_cb = state.reflection_cb;
  context->CSSetConstantBuffers(10u, 1u, &reflection_cb);
  const auto upload_reflection_cb = [&cb, context, &state](uint32_t hiz_stage) {
    cb.ssr_flags[3] = hiz_stage;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(context->Map(state.reflection_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) return false;
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(state.reflection_cb, 0u);
    return true;
  };
  if (!upload_reflection_cb(0u)) {
    saved_compute.Restore(context);
    scene_cb->Release();
    SetWaterReason(state, "cb_upload");
    return false;
  }

  PassBegin(context, profiler::WrvGpuRow::WATER_TRACE);
  // Depth pyramid from the water layer depth, filling the shared pyramid's top-left layer-sized region: stage 0 levels
  // 0..5, stage 1 level 5 into levels 6..9. wrv_hiz derives every level size from refl_dims, which is the layer here, so
  // the dispatch and the layer's extents are the padded layer size while the depth reads stop at the layer itself.
  const uint32_t hiz_w = CeilDiv(depth_desc.Width, 512u) * 512u;
  const uint32_t hiz_h = CeilDiv(depth_desc.Height, 512u) * 512u;
  {
    std::array<ID3D11UnorderedAccessView*, 6> lower_uavs = {state.hiz.uav[0], state.hiz.uav[1], state.hiz.uav[2],
                                                            state.hiz.uav[3], state.hiz.uav[4], state.hiz.uav[5]};
    context->CSSetShaderResources(0u, 1u, &depth);
    context->CSSetShader(state.hiz_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 6u, lower_uavs.data(), nullptr);
    context->Dispatch(CeilDiv(hiz_w, 32u), CeilDiv(hiz_h, 32u), 1u);
    context->CSSetUnorderedAccessViews(0u, 6u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 1u, kNullSrvs);
  }
  if (upload_reflection_cb(1u) && state.hiz_mip_srv[5] != nullptr) {
    std::array<ID3D11UnorderedAccessView*, 6> upper_uavs = {state.hiz.uav[6], state.hiz.uav[7], state.hiz.uav[8],
                                                            state.hiz.uav[9], nullptr, nullptr};
    const uint32_t level5_w = std::max(1u, hiz_w >> 5u);
    const uint32_t level5_h = std::max(1u, hiz_h >> 5u);
    context->CSSetShaderResources(0u, 1u, &state.hiz_mip_srv[5]);
    context->CSSetShader(state.hiz_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 6u, upper_uavs.data(), nullptr);
    context->Dispatch(CeilDiv(level5_w, 32u), CeilDiv(level5_h, 32u), 1u);
    context->CSSetUnorderedAccessViews(0u, 6u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 1u, kNullSrvs);
  }

  // Water trace: t0 depth, t1 mrt0, t2 roughness source, t3 pyramid, t4 scene colour, t5 motion, t7 sky, t8 the cached
  // environment cube (water's last miss fallback), t9 IS-FAST, t16 the world-cache entries, t17/t18 the front reflection
  // probe's depth and colour cubes the shared probe trace marches. b9 carries that probe's constants; a null buffer reads
  // zero, which selects "unavailable" and sends the texel to the miss fallback.
  {
    std::array<ID3D11ShaderResourceView*, 10> srvs = {
        depth,
        mrt0,
        NativeView(mrt1_view),
        state.hiz_srv,
        use_game_colour ? game_colour : (colour_source == 0u ? state.scene_color_srv : state.radiance_srv),
        motion_ok ? NativeView(temporal.motion) : nullptr,
        water_waves_bound ? state.water_wave_normal.srv : nullptr,
        state.sky_resolved.srv,
        env_cube,
        NativeView(temporal.isfast_noise),
    };
    // t16 world cache (optional), then the M3.24b probe pair every reflection now needs.
    std::array<ID3D11ShaderResourceView*, 3> refl_tail = {
        cache_bound ? state.refl_cache_srv : nullptr, state.probe_srv[0], state.probe_colour_srv[0]};
    std::array<ID3D11SamplerState*, 3> samplers = {nullptr, state.linear_sampler, state.point_sampler};
    std::array<ID3D11Buffer*, 1> probe_cb = {state.probe_cb};
    context->CSSetConstantBuffers(9u, 1u, probe_cb.data());
    context->CSSetShaderResources(0u, 10u, srvs.data());
    context->CSSetShaderResources(16u, 3u, refl_tail.data());
    context->CSSetSamplers(0u, 3u, samplers.data());
    context->CSSetShader(state.water_trace_cs, nullptr, 0u);
    std::array<ID3D11UnorderedAccessView*, 2> water_uavs = {state.water_refl.uav, state.water_source.uav};
    context->CSSetUnorderedAccessViews(0u, 2u, water_uavs.data(), nullptr);
    context->Dispatch(CeilDiv(depth_desc.Width, 8u), CeilDiv(depth_desc.Height, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 2u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 10u, kNullSrvs);
    context->CSSetShaderResources(16u, 3u, kNullSrvs);
    context->CSSetConstantBuffers(9u, 1u, kNullCbs);
    std::array<ID3D11SamplerState*, 3> null_samplers = {nullptr, nullptr, nullptr};
    context->CSSetSamplers(0u, 3u, null_samplers.data());
  }
  PassEnd(context, profiler::WrvGpuRow::WATER_TRACE);

  // M3.24h reflecting-floor height probe, water input: uses this draw's own layer depth and mrt0 and the scene constants
  // already bound at b0, so the next frame's probe centre can sit above the water surface.
  if (g_refl_probe >= 0.5f && ReflectionProbeHeight() > 0.f && state.probe_floor_cs != nullptr
      && state.probe_floor_uav != nullptr && state.probe_floor_staging != nullptr) {
    DispatchProbeFloor(context, 1u, 1u, nullptr, depth, mrt0, internal::g_render.camera_pos);
  }

  // M3.24h/M3.24m water hole fill: the same pull-push fill the surface trace runs, at the water layer's own size, using the
  // shared mip pass on a private pyramid. It runs for a probe thick hit while the probe and Probe Hole Fill are on, or in
  // Neighbour Fill (mode 1) with the probe off too; it is skipped for the Water Source and Water SSR Reject views so debug
  // colours are not blended. b10 still holds the reflection cb uploaded for the trace, which the apply pass reads for its
  // mode and confidence.
  if (state.water_fill.texture != nullptr && state.water_fill_srv != nullptr && state.water_fill_levels > 0u
      && state.water_source.texture != nullptr && state.water_fill_seed_cs != nullptr
      && state.refl_fill_mips_cs != nullptr && state.water_fill_apply_cs != nullptr
      && ((g_refl_probe >= 0.5f && g_refl_probe_hole_fill >= 0.5f) || fill_mode == 1u) && !fill_debug_view) {
    const uint32_t fill_groups_x = CeilDiv(depth_desc.Width, 8u);
    const uint32_t fill_groups_y = CeilDiv(depth_desc.Height, 8u);
    PassBegin(context, profiler::WrvGpuRow::WATER_HOLE_FILL);
    {
      std::array<ID3D11ShaderResourceView*, 2> srvs = {state.water_refl.srv, state.water_source.srv};
      context->CSSetShaderResources(0u, 2u, srvs.data());
      context->CSSetShader(state.water_fill_seed_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.water_fill.uav[0], nullptr);
      context->Dispatch(fill_groups_x, fill_groups_y, 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 2u, kNullSrvs);
    }
    context->CSSetShader(state.refl_fill_mips_cs, nullptr, 0u);
    for (uint32_t mip = 1u; mip < state.water_fill_levels; ++mip) {
      ID3D11ShaderResourceView* source = state.water_fill.srv[mip - 1u];
      ID3D11UnorderedAccessView* target = state.water_fill.uav[mip];
      const uint32_t mip_w = std::max(depth_desc.Width >> mip, 1u);
      const uint32_t mip_h = std::max(depth_desc.Height >> mip, 1u);
      context->CSSetShaderResources(0u, 1u, &source);
      context->CSSetUnorderedAccessViews(0u, 1u, &target, nullptr);
      context->Dispatch(CeilDiv(mip_w, 8u), CeilDiv(mip_h, 8u), 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 1u, kNullSrvs);
    }
    {
      std::array<ID3D11ShaderResourceView*, 2> srvs = {state.water_fill_srv, state.water_source.srv};
      context->CSSetShaderResources(0u, 2u, srvs.data());
      context->CSSetSamplers(1u, 1u, &state.linear_sampler);
      context->CSSetShader(state.water_fill_apply_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 1u, &state.water_refl.uav, nullptr);
      context->Dispatch(fill_groups_x, fill_groups_y, 1u);
      context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      context->CSSetSamplers(1u, 1u, kNullSamplers);
      context->CSSetShaderResources(0u, 2u, kNullSrvs);
    }
    PassEnd(context, profiler::WrvGpuRow::WATER_HOLE_FILL);
  }

  // M3.24m Game Style water temporal pass: reprojects the previous water output and clamps it to the current 3x3
  // neighbourhood, writing the ping-pong output and this frame's linear depth. Skipped for the Water Source and Water SSR
  // Reject views and modes 0/1; any skipped or changed frame, size, mode or debug view resets the history.
  bool water_temporal_ran = false;
  const bool water_temporal_ready = (fill_mode == 2u || cb.roughness[3] > 0.f) && !fill_debug_view
      && state.water_temporal_cs != nullptr && state.water_source.texture != nullptr
      && state.water_temporal[0].texture != nullptr && state.water_temporal[1].texture != nullptr
      && state.water_linear_depth[0].texture != nullptr && state.water_linear_depth[1].texture != nullptr;
  if (!water_temporal_ready) {
    state.water_temporal_state = {};
    state.water_temporal_history_valid = false;
  } else {
    const bool history_valid = fill_mode == 2u && motion_ok && state.water_temporal_state.valid
        && temporal.frame == state.water_temporal_state.frame + 1u
        && state.water_temporal_state.width == depth_desc.Width
        && state.water_temporal_state.height == depth_desc.Height
        && state.water_temporal_state.debug_view == debug_view;
    const uint32_t history_index = state.water_temporal_index;
    const uint32_t write_index = history_index ^ 1u;
    cb.flags[3] = history_valid ? 1u : 0u;
    if (upload_reflection_cb(0u)) {
      std::array<ID3D11ShaderResourceView*, 6> srvs = {
          state.water_refl.srv,
          state.water_temporal[history_index].srv,
          depth,
          state.water_linear_depth[history_index].srv,
          motion_ok ? NativeView(temporal.motion) : nullptr,
          state.water_source.srv,
      };
      std::array<ID3D11UnorderedAccessView*, 2> uavs = {
          state.water_temporal[write_index].uav, state.water_linear_depth[write_index].uav};
      std::array<ID3D11SamplerState*, 2> samplers = {state.point_sampler, state.linear_sampler};
      context->CSSetShaderResources(0u, 6u, srvs.data());
      context->CSSetSamplers(0u, 2u, samplers.data());
      context->CSSetShader(state.water_temporal_cs, nullptr, 0u);
      context->CSSetUnorderedAccessViews(0u, 2u, uavs.data(), nullptr);
      PassBegin(context, profiler::WrvGpuRow::WATER_TEMPORAL);
      context->Dispatch(CeilDiv(depth_desc.Width, 8u), CeilDiv(depth_desc.Height, 8u), 1u);
      PassEnd(context, profiler::WrvGpuRow::WATER_TEMPORAL);
      context->CSSetUnorderedAccessViews(0u, 2u, kNullUavs, nullptr);
      context->CSSetSamplers(0u, 2u, kNullSamplers);
      context->CSSetShaderResources(0u, 6u, kNullSrvs);
      state.water_temporal_index = write_index;
      state.water_temporal_state = {
          .frame = temporal.frame,
          .width = depth_desc.Width,
          .height = depth_desc.Height,
          .debug_view = debug_view,
          .valid = true,
      };
      state.water_temporal_history_valid = history_valid;
      water_temporal_ran = true;
      if (fill_mode != 2u) {
        state.water_temporal_state = {};
        state.water_temporal_history_valid = false;
      }
    } else {
      state.water_temporal_state = {};
      state.water_temporal_history_valid = false;
    }
  }
  saved_compute.Restore(context);
  scene_cb->Release();

  scene_dump::OnWater(context, depth, mrt0, depth_desc.Width, depth_desc.Height);

  ID3D11ShaderResourceView* water_view =
      water_temporal_ran ? state.water_temporal[state.water_temporal_index].srv : state.water_refl.srv;
  context->PSSetShaderResources(52u, 1u, &water_view);
  state.t52_bound = true;
  state.water_refl_bound = true;
  state.water_refl_active = true;
  state.water_hook = hook != nullptr ? hook : "unknown";
  SetWaterReason(state, "ok");
  WriteFlag(g_flag_targets.water_bound, 1.f);
  return true;
}

// Drops the water trace's t52 binding after the water SSR draw and clears the flag before any other draw can read it.
inline void OnWaterSsrDrawn(reshade::api::command_list* cmd_list) {
  WrvBackendState& state = g_backend;
  if (!state.water_refl_bound) return;
  UnbindSpec(cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr);
  state.water_refl_bound = false;
  WriteFlag(g_flag_targets.water_bound, 0.f);
}

// M3.8: both pre-tonemap captures ask this gate about the draw's PS t0. The tonemap hash draws twice in a frame in every
// game and only one call carries the real scene, so the gate records up to four calls and accepts a Texture2D at least as
// large as the internal depth whose resource no accepted call used yet and whose area is strictly larger than an earlier
// accepted call's. The first qualifying call is accepted; a later strictly larger one replaces it.
inline bool GateTonemapSceneCall(reshade::api::command_list* cmd_list) {
  WrvBackendState& state = g_backend;
  if (DesiredTier() == 0u) return false;
  if (state.scene_call_frame != state.frame_index) {
    state.scene_call_frame = state.frame_index;
    state.scene_call_count = 0u;
    state.scene_call_accepted = {};
    state.scene_call_resource = {};
  }
  if (state.scene_call_count >= state.scene_call_w.size()) return false;
  ID3D11DeviceContext* context = cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr;
  if (context == nullptr) return false;
  ID3D11ShaderResourceView* color = nullptr;
  context->PSGetShaderResources(0u, 1u, &color);
  if (color == nullptr) return false;
  ID3D11Resource* resource = nullptr;
  color->GetResource(&resource);
  color->Release();
  const uint32_t index = state.scene_call_count;
  ++state.scene_call_count;
  state.scene_call_w[index] = 0u;
  state.scene_call_h[index] = 0u;
  state.scene_call_format[index] = 0u;
  state.scene_call_accepted[index] = false;
  state.scene_call_resource[index] = resource;
  if (resource == nullptr) return false;
  D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  resource->GetType(&dimension);
  if (dimension != D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    resource->Release();
    return false;
  }
  auto* texture = static_cast<ID3D11Texture2D*>(resource);
  D3D11_TEXTURE2D_DESC desc = {};
  texture->GetDesc(&desc);
  state.scene_call_w[index] = desc.Width;
  state.scene_call_h[index] = desc.Height;
  state.scene_call_format[index] = static_cast<uint32_t>(desc.Format);
  int32_t accepted = -1;
  for (uint32_t candidate = 0u; candidate < state.scene_call_count; ++candidate) {
    if (state.scene_call_accepted[candidate]) accepted = static_cast<int32_t>(candidate);
  }
  const bool large_enough = desc.Width >= state.screen_w && desc.Height >= state.screen_h;
  const bool new_resource = accepted < 0 || resource != state.scene_call_resource[accepted];
  const bool strictly_larger = accepted < 0
      || static_cast<uint64_t>(desc.Width) * desc.Height
             > static_cast<uint64_t>(state.scene_call_w[accepted]) * state.scene_call_h[accepted];
  if (!large_enough || !new_resource || !strictly_larger) {
    resource->Release();
    return false;
  }
  if (accepted >= 0) state.scene_call_accepted[accepted] = false;
  state.scene_call_accepted[index] = true;
  resource->Release();
  return true;
}

// M3.2: keeps the lit HDR scene for the screen-space trace's "Previous frame" colour source. It runs inside the tonemap
// draw, where the game's own sky, fog, water and forward objects are already composited, and copies PS t0 into a
// WRV-owned texture of the same size and format, so a hit samples exactly the colour the game displayed one frame earlier
// (reprojected through the game's motion vectors). M3.12 gives that copy a mip chain where the format supports it, so a
// Mirror ray's hit can sample the footprint of its surface. The copy is skipped entirely for the "WRV radiance"
// source and for a call the scene gate rejected.
inline void OnSceneColourCapture(reshade::api::command_list* cmd_list, bool scene_accepted) {
  WrvBackendState& state = g_backend;
  ID3D11DeviceContext* context = cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr;
  if (scene_accepted && context != nullptr && WrvForwardGlassOn() && g_forward.glass_draw_count > 0u) {
    g_forward.glass_flush_source = "scene";
    g_forward.glass_flush_ps = 0u;
    RunForwardGlassReflections(context);
  }
  if (DesiredTier() == 0u || !ReflectionsActive() || g_refl_ssr < 0.5f) return;
  if (std::lround(g_refl_ssr_colour_source) != 0 || state.refl_guide_tex == nullptr) return;
  if (!scene_accepted) return;
  if (context == nullptr) return;
  ID3D11ShaderResourceView* color = nullptr;
  context->PSGetShaderResources(0u, 1u, &color);
  if (color == nullptr) return;
  ID3D11Resource* resource = nullptr;
  color->GetResource(&resource);
  color->Release();
  if (resource == nullptr) return;
  ID3D11Texture2D* texture = nullptr;
  D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  resource->GetType(&dimension);
  if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    texture = static_cast<ID3D11Texture2D*>(resource);
    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    if (desc.Format != state.scene_color_format || desc.Width != state.scene_color_w
        || desc.Height != state.scene_color_h) {
      ReleaseCom(state.scene_color_srv);
      ReleaseCom(state.scene_color_tex);
      state.vram_bytes = state.vram_bytes >= state.scene_color_bytes ? state.vram_bytes - state.scene_color_bytes : 0u;
      state.scene_color_bytes = 0u;
      state.scene_color_format = DXGI_FORMAT_UNKNOWN;
      state.scene_color_w = 0u;
      state.scene_color_h = 0u;
      state.scene_color_mips = 0u;
      ID3D11Device* device = nullptr;
      context->GetDevice(&device);
      // A mip chain lets WrvSsrTraceHit sample the scene at the footprint of the surface, so a Mirror ray still
      // blurs by roughness. GenerateMips needs a render-target format that supports mip autogen; anything else keeps the
      // single-mip SRV copy.
      UINT format_support = 0u;
      const bool mip_chain = device != nullptr && SUCCEEDED(device->CheckFormatSupport(desc.Format, &format_support))
          && (format_support & D3D11_FORMAT_SUPPORT_RENDER_TARGET) != 0u
          && (format_support & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN) != 0u;
      const D3D11_TEXTURE2D_DESC copy = {
          .Width = desc.Width,
          .Height = desc.Height,
          .MipLevels = mip_chain ? 0u : 1u,
          .ArraySize = 1u,
          .Format = desc.Format,
          .SampleDesc = {.Count = 1u, .Quality = 0u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = mip_chain ? static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET)
                                 : static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE),
          .MiscFlags = mip_chain ? static_cast<UINT>(D3D11_RESOURCE_MISC_GENERATE_MIPS) : 0u,
      };
      if (device != nullptr) {
        if (SUCCEEDED(device->CreateTexture2D(&copy, nullptr, &state.scene_color_tex))
            && SUCCEEDED(device->CreateShaderResourceView(state.scene_color_tex, nullptr, &state.scene_color_srv))) {
          D3D11_TEXTURE2D_DESC created = {};
          state.scene_color_tex->GetDesc(&created);
          state.scene_color_format = desc.Format;
          state.scene_color_w = desc.Width;
          state.scene_color_h = desc.Height;
          state.scene_color_mips = created.MipLevels;
          state.scene_color_bytes = static_cast<uint64_t>(desc.Width) * desc.Height * 8u;
          if (created.MipLevels > 1u) {
            state.scene_color_bytes = state.scene_color_bytes * 4u / 3u;
          }
          state.vram_bytes += state.scene_color_bytes;
        } else {
          ReleaseCom(state.scene_color_srv);
          ReleaseCom(state.scene_color_tex);
          state.scene_color_format = DXGI_FORMAT_UNKNOWN;
          state.scene_color_w = 0u;
          state.scene_color_h = 0u;
          state.scene_color_mips = 0u;
        }
        device->Release();
      }
    }
    if (state.scene_color_tex != nullptr) {
      profiler::Begin(context, profiler::WrvGpuRow::REFL_SCENE_COPY);
      // CopySubresourceRegion because CopyResource needs matching mip counts; the chain is generated in place.
      context->CopySubresourceRegion(state.scene_color_tex, 0u, 0u, 0u, 0u, texture, 0u, nullptr);
      if (state.scene_color_mips > 1u) {
        context->GenerateMips(state.scene_color_srv);
      }
      profiler::End(context, profiler::WrvGpuRow::REFL_SCENE_COPY);
      state.scene_color_copied_frame = state.frame_index;
    }
  }
  resource->Release();
}

// One screen-derived reflection writer's inputs: this frame's accepted tonemap colour, the lighting depth and mrt0, the
// lighting draw's scene-constant copy and the pass constants both writers upload. The world-cache write and the probe
// colour write read the same frame of the same scene, so both acquire them here and only their own gate and target differ.
struct WrvTonemapWriteInputs {
  ID3D11DeviceContext* context = nullptr;
  ID3D11ShaderResourceView* color = nullptr;
  ID3D11ShaderResourceView* depth = nullptr;
  ID3D11ShaderResourceView* mrt0 = nullptr;
  ID3D11Buffer* scene_cb = nullptr;
  WrvPassCb pass = {};
  bool ok = false;
  const char* reason = "off";

  void Release() {
    if (color != nullptr) color->Release();
    color = nullptr;
  }
};

// The shared half of both writers' gates: the frame's accepted tonemap call, the frame's own lighting draw with its
// scene-constant copy, and the colour, depth and mrt0 views they write from.
inline WrvTonemapWriteInputs AcquireTonemapWriteInputs(reshade::api::command_list* cmd_list,
                                                       reshade::api::resource_view depth_view,
                                                       reshade::api::resource_view mrt0_view, bool scene_accepted) {
  WrvBackendState& state = g_backend;
  WrvTonemapWriteInputs inputs = {};
  if (!scene_accepted) {
    inputs.reason = "scene_skipped";
    return inputs;
  }
  if (state.sky_last_lighting_frame != state.frame_index) {
    inputs.reason = "stale_lighting";
    return inputs;
  }
  inputs.context = cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr;
  if (inputs.context == nullptr) {
    inputs.reason = "no_context";
    return inputs;
  }
  inputs.context->PSGetShaderResources(0u, 1u, &inputs.color);
  inputs.depth = NativeView(depth_view);
  inputs.mrt0 = NativeView(mrt0_view);
  inputs.scene_cb = state.sky_scene_copied_frame == state.frame_index
      ? state.sky_scene_cb[state.sky_scene_cb_index]
      : nullptr;
  if (inputs.color == nullptr || inputs.depth == nullptr || inputs.scene_cb == nullptr) {
    inputs.reason = inputs.color == nullptr ? "no_color" : (inputs.depth == nullptr ? "no_depth" : "no_scene_cb");
    inputs.Release();
    return inputs;
  }
  inputs.pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  inputs.pass.flags[2] = static_cast<uint32_t>(g_game_profile) - 1u;
  inputs.pass.trace_state[2] = std::bit_cast<uint32_t>(std::clamp(g_refl_cache_response, 0.05f, 1.f));
  // Bit 0: mrt0 is available for the character test. The frame index the entries are stamped with is b11's, which the
  // lighting draw uploaded this frame.
  inputs.pass.trace_state[3] = inputs.mrt0 != nullptr ? 1u : 0u;
  inputs.reason = "ok";
  inputs.ok = true;
  return inputs;
}

// M3.21: writes the reflection world cache from the same pre-tonemap HDR scene the sky and screen-space captures read. The
// gate only lets the frame's accepted tonemap call, the frame's own lighting draw and its scene-constant copy through, and
// the write runs once per frame. Each pixel's lit colour is inserted at its world cell, so the table holds the scene at
// fixed world positions instead of a panorama from one viewpoint. While a debug view is on the write does not run at all,
// so the views see one frozen cache and never WRV's own debug output.
inline void OnReflectionCacheCapture(reshade::api::command_list* cmd_list, reshade::api::resource_view depth_view,
                                     reshade::api::resource_view mrt0_view, bool scene_accepted) {
  WrvBackendState& state = g_backend;
  if (state.refl_cache_frame == state.frame_index) return;
  // A debug view shows the cache itself or a pass's own output, so the write freezes while one is on. The cache is not
  // released: its entries stay valid and the lookup keeps reading the frozen table.
  if (RequestedDebugView() != 0u) {
    state.refl_cache_reason = "debug_view";
    return;
  }
  state.refl_cache_reason = "off";
  if (DesiredTier() == 0u || !ReflectionsActive() || g_refl_cache < 0.5f) {
    ReleaseReflectionCache(state);
    return;
  }
  if (state.refl_guide_tex == nullptr) {
    state.refl_cache_reason = "no_chain";
    return;
  }
  if (state.refl_cache_write_cs == nullptr) {
    state.refl_cache_reason = "no_shader";
    return;
  }
  WrvTonemapWriteInputs inputs = AcquireTonemapWriteInputs(cmd_list, depth_view, mrt0_view, scene_accepted);
  if (!inputs.ok) {
    state.refl_cache_reason = inputs.reason;
    return;
  }

  ID3D11Device* device = nullptr;
  inputs.context->GetDevice(&device);
  // The default reason for a cache that did not materialise; a creation failure inside overwrites it with its own.
  state.refl_cache_reason = "no_cache";
  const bool cache_ready = EnsureReflectionCache(device, inputs.context);
  if (device != nullptr) device->Release();
  if (!cache_ready) {
    inputs.Release();
    return;
  }

  SavedComputeState saved_compute;
  saved_compute.Save(inputs.context);
  BindComputeConstants(inputs.context, inputs.scene_cb);
  UploadPassConstants(inputs.context, inputs.pass);

  std::array<ID3D11ShaderResourceView*, 3> srvs = {inputs.color, inputs.depth, inputs.mrt0};
  PassBegin(inputs.context, profiler::WrvGpuRow::REFL_CACHE);
  inputs.context->CSSetShaderResources(0u, 3u, srvs.data());
  inputs.context->CSSetShader(state.refl_cache_write_cs, nullptr, 0u);
  inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.refl_cache_uav, nullptr);
  inputs.context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
  inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
  PassEnd(inputs.context, profiler::WrvGpuRow::REFL_CACHE);
  inputs.context->CSSetShaderResources(0u, 3u, kNullSrvs);
  saved_compute.Restore(inputs.context);
  inputs.Release();

  state.refl_cache_frame = state.frame_index;
  state.refl_cache_reason = "ok";
}

// M3.23b: fills the front probe's colour cube from the screen so a probe reflection hit reads the exact lit colour of the
// surface it hit instead of the world cache's cell-coloured estimate. It runs at the same tonemap draw and through the same
// acquire as the world-cache write, but on its own gate, because it must keep running while the world cache is off.
// Like the world cache it freezes while a debug view is on, so the cube never holds WRV's own debug colours.
inline void OnProbeColourCapture(reshade::api::command_list* cmd_list, reshade::api::resource_view depth_view,
                                 reshade::api::resource_view mrt0_view, bool scene_accepted) {
  WrvBackendState& state = g_backend;
  if (state.probe_colour_frame == state.frame_index) return;
  if (RequestedDebugView() != 0u) {
    state.probe_colour_reason = "debug_view";
    return;
  }
  state.probe_colour_reason = "off";
  if (DesiredTier() == 0u || !ReflectionsActive() || g_refl_probe < 0.5f || g_refl_probe_colour < 0.5f) return;
  const bool swap_ready = state.probe_swap_ready && state.probe_srv[1] != nullptr
      && state.probe_colour_srv[1] != nullptr && state.probe_colour_uav[1] != nullptr;
  if ((!state.probe_front_valid && !swap_ready) || state.probe_srv[0] == nullptr
      || state.probe_colour_srv[0] == nullptr || state.probe_colour_uav[0] == nullptr
      || state.probe_cb == nullptr) {
    state.probe_colour_reason = "no_probe";
    return;
  }
  if (state.probe_colour_cs == nullptr) {
    state.probe_colour_reason = "no_shader";
    return;
  }
  // The pass loads the texel it replaces through the UAV to blend toward the new colour, and that load is only defined with
  // typed RGBA16F UAV loads, so the pass does not run without them and the cube stays unseen (the world cache covers it).
  if (!state.typed_uav_load) {
    state.probe_colour_reason = "no_typed_load";
    return;
  }
  WrvTonemapWriteInputs inputs = AcquireTonemapWriteInputs(cmd_list, depth_view, mrt0_view, scene_accepted);
  if (!inputs.ok) {
    state.probe_colour_reason = inputs.reason;
    return;
  }

  SavedComputeState saved_compute;
  saved_compute.Save(inputs.context);
  BindComputeConstants(inputs.context, inputs.scene_cb);
  UploadPassConstants(inputs.context, inputs.pass);
  ID3D11Buffer* probe_cb = state.probe_cb;
  std::array<ID3D11SamplerState*, 1> samplers = {state.linear_sampler};
  const uint32_t probe_groups = CeilDiv(state.probe_resolution, 8u);
  if (swap_ready) {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (state.probe_front_valid && state.probe_colour_gather_cs != nullptr) {
      WrvProbeCb gather_cb = state.probe_cb_snapshot;
      for (uint32_t axis = 0u; axis < 3u; ++axis) {
        gather_cb.front_centre[axis] = state.probe_front_centre[axis];
        gather_cb.back_centre[axis] = state.probe_back_centre[axis];
      }
      gather_cb.front_centre[3] = 1.f;
      gather_cb.params[2] = 1.f;
      if (SUCCEEDED(inputs.context->Map(state.probe_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
        std::memcpy(mapped.pData, &gather_cb, sizeof(gather_cb));
        inputs.context->Unmap(state.probe_cb, 0u);
      }
      std::array<ID3D11ShaderResourceView*, 3> gather_srvs = {
          state.probe_srv[0], state.probe_colour_srv[0], state.probe_srv[1]};
      inputs.context->CSSetConstantBuffers(9u, 1u, &probe_cb);
      inputs.context->CSSetShaderResources(0u, 3u, gather_srvs.data());
      inputs.context->CSSetShader(state.probe_colour_gather_cs, nullptr, 0u);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_colour_uav[1], nullptr);
      inputs.context->Dispatch(probe_groups, probe_groups, kWrvFaceCount);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      inputs.context->CSSetShaderResources(0u, 3u, kNullSrvs);
      inputs.context->CSSetConstantBuffers(9u, 1u, kNullCbs);
    }

    WrvProbeCb back_cb = state.probe_cb_snapshot;
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      back_cb.front_centre[axis] = state.probe_back_centre[axis];
      back_cb.back_centre[axis] = state.probe_back_centre[axis];
    }
    back_cb.front_centre[3] = 1.f;
    back_cb.params[2] = 0.f;
    if (SUCCEEDED(inputs.context->Map(state.probe_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, &back_cb, sizeof(back_cb));
      inputs.context->Unmap(state.probe_cb, 0u);
    }

    if (state.probe_calibrate_accum_cs != nullptr && state.probe_calibrate_apply_cs != nullptr
        && state.probe_calib_accum_uav != nullptr && state.probe_calib_accum_srv != nullptr) {
      const UINT zero_uint[4] = {0u, 0u, 0u, 0u};
      inputs.context->ClearUnorderedAccessViewUint(state.probe_calib_accum_uav, zero_uint);
      std::array<ID3D11ShaderResourceView*, 5> accum_srvs = {
          inputs.color, inputs.depth, inputs.mrt0, state.probe_srv[1], state.probe_colour_srv[1]};
      inputs.context->CSSetConstantBuffers(9u, 1u, &probe_cb);
      inputs.context->CSSetShaderResources(0u, 5u, accum_srvs.data());
      inputs.context->CSSetSamplers(0u, 1u, samplers.data());
      inputs.context->CSSetShader(state.probe_calibrate_accum_cs, nullptr, 0u);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_calib_accum_uav, nullptr);
      inputs.context->Dispatch(probe_groups, probe_groups, kWrvFaceCount);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      inputs.context->CSSetShaderResources(0u, 5u, kNullSrvs);
      inputs.context->CSSetSamplers(0u, 1u, kNullSamplers);

      std::array<ID3D11ShaderResourceView*, 2> apply_srvs = {state.probe_calib_accum_srv, state.probe_srv[1]};
      inputs.context->CSSetShaderResources(0u, 2u, apply_srvs.data());
      inputs.context->CSSetShader(state.probe_calibrate_apply_cs, nullptr, 0u);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_colour_uav[1], nullptr);
      inputs.context->Dispatch(probe_groups, probe_groups, kWrvFaceCount);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      inputs.context->CSSetShaderResources(0u, 2u, kNullSrvs);
      inputs.context->CSSetConstantBuffers(9u, 1u, kNullCbs);
    }

    WrvPassCb swap_pass = inputs.pass;
    swap_pass.trace_state[2] = std::bit_cast<uint32_t>(1.0f);
    UploadPassConstants(inputs.context, swap_pass);
    std::array<ID3D11ShaderResourceView*, 4> back_srvs = {inputs.color, inputs.depth, inputs.mrt0, state.probe_srv[1]};
    inputs.context->CSSetConstantBuffers(9u, 1u, &probe_cb);
    inputs.context->CSSetShaderResources(0u, 4u, back_srvs.data());
    inputs.context->CSSetSamplers(0u, 1u, samplers.data());
    inputs.context->CSSetShader(state.probe_colour_cs, nullptr, 0u);
    inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_colour_uav[1], nullptr);
    PassBegin(inputs.context, profiler::WrvGpuRow::REFL_PROBE_COLOUR);
    inputs.context->Dispatch(probe_groups, probe_groups, kWrvFaceCount);
    PassEnd(inputs.context, profiler::WrvGpuRow::REFL_PROBE_COLOUR);
    inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
    inputs.context->CSSetShaderResources(0u, 4u, kNullSrvs);
    inputs.context->CSSetSamplers(0u, 1u, kNullSamplers);
    inputs.context->CSSetConstantBuffers(9u, 1u, kNullCbs);

    DispatchProbeColourMips(inputs.context, 1u);
    FinalizeFrontProbeSwap(inputs.context);
    UploadPassConstants(inputs.context, inputs.pass);
    state.probe_cb_snapshot = back_cb;
    if (SUCCEEDED(inputs.context->Map(state.probe_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, &back_cb, sizeof(back_cb));
      inputs.context->Unmap(state.probe_cb, 0u);
    }
  } else {
    if (state.probe_front_needs_calibration && state.probe_calibrate_accum_cs != nullptr
        && state.probe_calibrate_apply_cs != nullptr && state.probe_calib_accum_uav != nullptr
        && state.probe_calib_accum_srv != nullptr) {
      const UINT zero_uint[4] = {0u, 0u, 0u, 0u};
      inputs.context->ClearUnorderedAccessViewUint(state.probe_calib_accum_uav, zero_uint);
      std::array<ID3D11ShaderResourceView*, 5> accum_srvs = {
          inputs.color, inputs.depth, inputs.mrt0, state.probe_srv[0], state.probe_colour_srv[0]};
      inputs.context->CSSetConstantBuffers(9u, 1u, &probe_cb);
      inputs.context->CSSetShaderResources(0u, 5u, accum_srvs.data());
      inputs.context->CSSetSamplers(0u, 1u, samplers.data());
      inputs.context->CSSetShader(state.probe_calibrate_accum_cs, nullptr, 0u);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_calib_accum_uav, nullptr);
      inputs.context->Dispatch(probe_groups, probe_groups, kWrvFaceCount);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      inputs.context->CSSetShaderResources(0u, 5u, kNullSrvs);
      inputs.context->CSSetSamplers(0u, 1u, kNullSamplers);

      std::array<ID3D11ShaderResourceView*, 2> apply_srvs = {state.probe_calib_accum_srv, state.probe_srv[0]};
      inputs.context->CSSetShaderResources(0u, 2u, apply_srvs.data());
      inputs.context->CSSetShader(state.probe_calibrate_apply_cs, nullptr, 0u);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_colour_uav[0], nullptr);
      inputs.context->Dispatch(probe_groups, probe_groups, kWrvFaceCount);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      inputs.context->CSSetShaderResources(0u, 2u, kNullSrvs);
      inputs.context->CSSetConstantBuffers(9u, 1u, kNullCbs);
      state.probe_front_needs_calibration = false;
    }
    std::array<ID3D11ShaderResourceView*, 4> srvs = {inputs.color, inputs.depth, inputs.mrt0, state.probe_srv[0]};
    inputs.context->CSSetConstantBuffers(9u, 1u, &probe_cb);
    inputs.context->CSSetShaderResources(0u, 4u, srvs.data());
    inputs.context->CSSetSamplers(0u, 1u, samplers.data());
    inputs.context->CSSetShader(state.probe_colour_cs, nullptr, 0u);
    inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_colour_uav[0], nullptr);
    PassBegin(inputs.context, profiler::WrvGpuRow::REFL_PROBE_COLOUR);
    inputs.context->Dispatch(probe_groups, probe_groups, kWrvFaceCount);
    PassEnd(inputs.context, profiler::WrvGpuRow::REFL_PROBE_COLOUR);
    inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
    inputs.context->CSSetShaderResources(0u, 4u, kNullSrvs);
    inputs.context->CSSetSamplers(0u, 1u, kNullSamplers);
    inputs.context->CSSetConstantBuffers(9u, 1u, kNullCbs);
    // M3.24a: the write touched mip 0 only, so the front cube's chain is rebuilt from it before anything reads a LOD.
    DispatchProbeColourMips(inputs.context, 0u);
  }
  if (g_wrv_multi_probe_remote >= 0.5f && state.probe_extra_slots >= 1u
      && state.extra_probe_valid[state.probe_extra_slots - 1u] && state.probe_remote_depth_srv != nullptr
      && state.probe_remote_colour_uav != nullptr) {
    const uint32_t remote_idx = state.probe_extra_slots - 1u;
    const WrvProbeCb saved_cb = state.probe_cb_snapshot;
    WrvProbeCb remote_cb = saved_cb;
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      remote_cb.front_centre[axis] = state.extra_probe_centres[remote_idx][axis];
    }
    remote_cb.front_centre[3] = 1.f;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(inputs.context->Map(state.probe_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      std::memcpy(mapped.pData, &remote_cb, sizeof(remote_cb));
      inputs.context->Unmap(state.probe_cb, 0u);
      std::array<ID3D11ShaderResourceView*, 4> remote_srvs = {inputs.color, inputs.depth, inputs.mrt0,
                                                              state.probe_remote_depth_srv};
      inputs.context->CSSetConstantBuffers(9u, 1u, &probe_cb);
      inputs.context->CSSetShaderResources(0u, 4u, remote_srvs.data());
      inputs.context->CSSetSamplers(0u, 1u, samplers.data());
      inputs.context->CSSetShader(state.probe_colour_cs, nullptr, 0u);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, &state.probe_remote_colour_uav, nullptr);
      inputs.context->Dispatch(CeilDiv(state.probe_resolution, 8u), CeilDiv(state.probe_resolution, 8u),
                               kWrvFaceCount);
      inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
      inputs.context->CSSetShaderResources(0u, 4u, kNullSrvs);
      inputs.context->CSSetSamplers(0u, 1u, kNullSamplers);
      inputs.context->CSSetConstantBuffers(9u, 1u, kNullCbs);
      if (state.probe_colour_mips_cs != nullptr) {
        inputs.context->CSSetShader(state.probe_colour_mips_cs, nullptr, 0u);
        for (uint32_t mip = 1u; mip < state.probe_colour_mips; ++mip) {
          ID3D11ShaderResourceView* source = state.probe_remote_colour_mip_srv[mip - 1u];
          ID3D11UnorderedAccessView* target = state.probe_remote_colour_mip_uav[mip];
          if (source == nullptr || target == nullptr) continue;
          const uint32_t side = std::max(state.probe_resolution >> mip, 1u);
          inputs.context->CSSetShaderResources(0u, 1u, &source);
          inputs.context->CSSetUnorderedAccessViews(0u, 1u, &target, nullptr);
          inputs.context->Dispatch(CeilDiv(side, 8u), CeilDiv(side, 8u), kWrvFaceCount);
          inputs.context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
          inputs.context->CSSetShaderResources(0u, 1u, kNullSrvs);
        }
      }
      if (SUCCEEDED(inputs.context->Map(state.probe_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
        std::memcpy(mapped.pData, &saved_cb, sizeof(saved_cb));
        inputs.context->Unmap(state.probe_cb, 0u);
      }
    }
  }
  saved_compute.Restore(inputs.context);
  inputs.Release();

  state.probe_colour_frame = state.frame_index;
  state.probe_colour_reason = "ok";
}

// M2.8b: remembers the sky from the pre-tonemap HDR scene, where the game's own sky has already drawn. The capture and
// resolve run here, inside the tonemap draw, and save and restore the compute state exactly like the lighting passes.
// `depth_view` is the add-on's captured lighting depth and must belong to this frame, and the scene constants are the copy
// RunLightingPasses made on the same frame; a missing or stale one skips the capture rather than teaching the trace an old
// sky.
inline void OnSkyCapture(reshade::api::command_list* cmd_list, reshade::api::resource_view depth_view,
                         bool scene_accepted) {
  WrvBackendState& state = g_backend;
  const SpikeScope sky_scope(&state.spike_frame.sky_capture_us, profiler::Measuring());
  state.sky_skip_reason = "off";
  if (DesiredTier() == 0u || !GiActive() || g_sky_light < 0.5f) return;
  if (!scene_accepted) {
    state.sky_skip_reason = "scene_skipped";
    return;
  }
  if (state.sky_capture[0].texture == nullptr || state.sky_resolved.texture == nullptr
      || state.sky_capture_cs == nullptr || state.sky_resolve_cs == nullptr) {
    state.sky_skip_reason = "no_resources";
    return;
  }
  ID3D11DeviceContext* context = cmd_list != nullptr ? GetImmediateContext(cmd_list) : nullptr;
  if (context == nullptr) {
    state.sky_skip_reason = "no_context";
    return;
  }
  if (state.sky_last_lighting_frame != state.frame_index) {
    state.sky_skip_reason = "stale_lighting";
    return;
  }

  ID3D11ShaderResourceView* color = nullptr;
  context->PSGetShaderResources(0u, 1u, &color);
  ID3D11ShaderResourceView* depth = NativeView(depth_view);
  ID3D11Buffer* scene_cb = (state.sky_scene_copied_frame == state.frame_index
                                ? state.sky_scene_cb[state.sky_scene_cb_index]
                                : nullptr);
  if (color == nullptr || depth == nullptr || scene_cb == nullptr) {
    if (color != nullptr) color->Release();
    state.sky_skip_reason = color == nullptr ? "no_color" : (depth == nullptr ? "no_depth" : "no_scene_cb");
    return;
  }

  SavedComputeState saved_compute;
  saved_compute.Save(context);
  WrvPassCb pass = {};
  pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  pass.flags[3] = static_cast<uint32_t>(state.frame_index);
  BindComputeConstants(context, scene_cb);
  UploadPassConstants(context, pass);

  const uint32_t read = state.sky_index;
  const uint32_t write = read ^ 1u;
  std::array<ID3D11ShaderResourceView*, 3> capture_srvs = {color, depth, state.sky_capture[read].srv};
  std::array<ID3D11SamplerState*, 2> samplers = {state.point_sampler, state.linear_sampler};
  context->CSSetShaderResources(0u, 3u, capture_srvs.data());
  context->CSSetSamplers(0u, 2u, samplers.data());
  context->CSSetShader(state.sky_capture_cs, nullptr, 0u);
  context->CSSetUnorderedAccessViews(0u, 1u, &state.sky_capture[write].uav, nullptr);
  PassBegin(context, profiler::WrvGpuRow::SKY_CAPTURE);
  context->Dispatch(CeilDiv(kWrvSkySize, 8u), CeilDiv(kWrvSkySize, 8u), 1u);
  PassEnd(context, profiler::WrvGpuRow::SKY_CAPTURE);
  context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
  context->CSSetShaderResources(0u, 3u, kNullSrvs);

  context->CSSetShaderResources(0u, 1u, &state.sky_capture[write].srv);
  context->CSSetShader(state.sky_resolve_cs, nullptr, 0u);
  context->CSSetUnorderedAccessViews(0u, 1u, &state.sky_resolved.uav, nullptr);
  PassBegin(context, profiler::WrvGpuRow::SKY_RESOLVE);
  context->Dispatch(CeilDiv(kWrvSkySize, 8u), CeilDiv(kWrvSkySize, 8u), 1u);
  PassEnd(context, profiler::WrvGpuRow::SKY_RESOLVE);
  context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
  context->CSSetShaderResources(0u, 1u, kNullSrvs);
  context->CSSetSamplers(0u, 2u, kNullSamplers);
  saved_compute.Restore(context);
  color->Release();

  state.sky_index = write;
  state.sky_captured_frame = state.frame_index;
  state.sky_skip_reason = "captured";
}

inline void FlushPendingForwardGlassIfRead(reshade::api::command_list* cmd_list, ID3D11DeviceContext* context) {
  if (context == nullptr || g_forward.glass_draw_count == 0u || g_forward.glass_rtv0_resource == nullptr
      || !WrvForwardGlassOn()) {
    return;
  }
  ID3D11ShaderResourceView* ps_t0 = nullptr;
  context->PSGetShaderResources(0u, 1u, &ps_t0);
  if (ps_t0 == nullptr) return;
  ID3D11Resource* ps_t0_res = nullptr;
  ps_t0->GetResource(&ps_t0_res);
  const bool match = (ps_t0_res == g_forward.glass_rtv0_resource);
  if (ps_t0_res != nullptr) ps_t0_res->Release();
  if (!match) {
    ps_t0->Release();
    return;
  }
  const uint32_t flush_ps =
      cmd_list != nullptr
          ? renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader)
          : 0u;
  g_forward.glass_flush_source = "read";
  g_forward.glass_flush_ps = flush_ps;
  ID3D11ShaderResourceView* null_srv = nullptr;
  context->PSSetShaderResources(0u, 1u, &null_srv);
  RunForwardGlassReflections(context);
  context->PSSetShaderResources(0u, 1u, &ps_t0);
  ps_t0->Release();
  ClearForwardGlassDraws();
  g_forward.glass_replay_frame = std::numeric_limits<uint64_t>::max();
  g_forward.lod_transparent_clear_frame = std::numeric_limits<uint64_t>::max();
}

inline void ObserveWrvDraw(falcom_capture::ObservedDraw* observed, const internal::DrawCall& call) {
  if (observed == nullptr || observed->cmd_list == nullptr) return;
  auto* cmd_list = observed->cmd_list;
  const uint32_t tier = DesiredTier();
  WrvBackendState& state = g_backend;
  if (tier == 0u) {
    if (state.tier != 0u || state.t53_bound || state.t51_bound || state.t52_bound) {
      if (state.t53_bound || state.t51_bound || state.t52_bound) {
        if (ID3D11DeviceContext* context = GetImmediateContext(cmd_list); context != nullptr) {
          UnbindDebug(context);
          UnbindGi(context);
          UnbindSpec(context);
        }
      }
      if (state.tier != 0u) ReleaseAll(state);
      state.t53_bound = false;
      state.t51_bound = false;
      state.t52_bound = false;
      state.refl_bound_frame = false;
    }
    state.failed_tier = 0u;
    // Returning to Off clears every failure; an unsupported game's reason is re-latched by DesiredTier each draw.
    if (EffectiveTier() == 0u) {
      state.backend_reason = WrvReasonCode::NONE;
      state.backend_status = "off";
    }
    WriteFlag(g_flag_targets.enabled, 0.f);
    WriteFlag(g_flag_targets.debug_bound, 0.f);
    WriteFlag(g_flag_targets.gi_bound, 0.f);
    WriteFlag(g_flag_targets.fill_replace, 0.f);
    WriteFlag(g_flag_targets.char_ambient_replace, 0.f);
    WriteFlag(g_flag_targets.ao_bound, 0.f);
    WriteFlag(g_flag_targets.char_ao, 0.f);
    WriteFlag(g_flag_targets.ao_mode, 0.f);
    WriteFlag(g_flag_targets.spec_bound, 0.f);
    WriteFlag(g_flag_targets.water_bound, 0.f);
    WriteFlag(g_flag_targets.water_insert, 0.f);
    return;
  }
  ID3D11DeviceContext* context = GetImmediateContext(cmd_list);
  if (context == nullptr) return;
  FlushPendingForwardGlassIfRead(cmd_list, context);
  // M2.4/M2.10: the whole observation, voxel reissue included, is timed while the profiler or the debug log is on: two
  // clock reads on every draw of the frame would otherwise be most of what the recorder measures.
  const SpikeScope observe_scope(&state.spike_frame.observe_us, profiler::Measuring());

  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (device == nullptr) return;
  if (state.tier != 0u && state.tier != tier) {
    UnbindDebug(context);
    UnbindGi(context);
    UnbindSpec(context);
  }
  const bool resources_ready = EnsureWorldResources(device, context, tier);
  if (!resources_ready) {
    device->Release();
    return;
  }

  const auto& render = internal::g_render;
  const uint64_t frame = render.frame;
  if (state.last_seen_frame != frame) {
    state.last_seen_frame = frame;
    state.frame_index = frame;
    scene_dump::OnFrameStart(device, g_game_profile, render.depth_inverted, render.depth_w, render.depth_h,
                             render.camera_pos);
    // M2.10: open the profiler frame before any WRV pass can bracket a GPU pair.
    profiler::BeginFrame(context, frame);
    state.profiler_last_draws_observed = internal::g_render.draws_observed;
    state.frame_origin_steps = 0u;
    state.frame_mips_refreshed = 0u;
    for (uint32_t& slices : state.frame_relight_slices) slices = 0u;
    // A frame starts with no verdict: OnLightingDrawn publishes this frame's result, and a frame without a lighting
    // draw must report "none" instead of the previous frame's answer.
    ClearLightingBindVerdict(state);
    state.frame_keys.clear();
    state.frame_reissues = 0u;
    state.frame_indirect_reissues = 0u;
    state.static_cache_frame_captures = 0u;
    state.frame_oversized_reissues = 0u;
    state.frame_cache_hits = 0u;
    state.frame_shadow_dedup_hits = 0u;
    state.frame_reissue_triangles = 0u;
    state.frame_foliage_skipped_camera = 0u;
    state.frame_foliage_skipped_shadow = 0u;
    // M3.4: the water trace's verdict is per frame, so a frame without a water SSR draw cannot report the last one.
    state.prev_water_refl_active = state.water_refl_active;
    const bool forward_prev_current = (g_forward.stats_frame == frame)
        || (frame > 0u && g_forward.stats_frame == frame - 1u);
    state.prev_forward_refl_draws = forward_prev_current
        ? (g_forward.glass_exports + g_forward.opaque_exports + g_forward.glass_draw_count + g_forward.draw_count)
        : 0u;
    state.water_refl_active = false;
    state.water_refl_bound = false;
    state.water_temporal_history_valid = false;
    state.water_hook = "none";
    state.water_reason = "none";
    // M3.24p: the wave normal reissue's draw count and clear are per frame. M3.24q: its reason follows.
    state.water_wave_draws = 0u;
    state.water_wave_reason = "none";
    state.water_wave_cleared = false;
    WriteFlag(g_flag_targets.water_insert, 0.f);
    // A wave is done once a whole frame admitted no uncaptured draw, or once a wave that still has queued work outlives
    // the wave cap: a key whose constant-buffer or indirect argument offsets change every frame misses every
    // frame, so the clean-frame test alone would never let it end and the epoch would stall. A wave requested while one
    // ran (an origin step, or a cap deferral, which always follows at least one reissue in its frame and so keeps the wave
    // alive that way) starts here, and takes the clipmap epoch that is current now: keys still stamped with the finished
    // wave's epoch stay hits while that epoch is unchanged, so a deferral never re-queues the whole set.
    const uint64_t wave_cap = state.tier == static_cast<uint32_t>(WrvTier::Custom)
        ? static_cast<uint64_t>(std::clamp(std::lround(g_custom_applied.wave_frames), 1L, 600L))
        : kRecaptureWaveMaxFrames;
    if (state.recapture_wave_active
        && (state.frame_uncaptured_seen == 0u
            || (state.recapture_pending
                && state.frame_index - state.recapture_wave_start_frame >= wave_cap))) {
      state.recapture_wave_active = false;
    }
    if (!state.recapture_wave_active && state.recapture_pending) {
      state.recapture_wave_active = true;
      state.recapture_pending = false;
      // A chained wave is ordinary work, not a teleport: the burst caps belong to the teleport that started the chain.
      state.recapture_burst = false;
      state.recapture_wave_start_frame = state.frame_index;
      state.capture_wave_epoch = state.clipmap_epoch;
    }
    // M2.6: a changed exclusion policy invalidates everything the previous one baked into the voxel volume, so the world
    // is wiped once and re-captured as a burst. The first activation only seeds the state: the volume it was allocated
    // with already matches, and reading it as a change would wipe a world that was just built.
    const bool exclusion = g_ao_exclude_foliage >= 0.5f;
    if (state.world_foliage_exclusion_valid && state.world_foliage_exclusion != exclusion) {
      ClearWorldResources(context, state);
      RestartStaticCapture(state);
    }
    state.world_foliage_exclusion = exclusion;
    state.world_foliage_exclusion_valid = true;
    state.frame_uncaptured_seen = 0u;
    // M3.24h: clear the floor slots and consume the previous frame's readback before the probe centre is chosen, so a new
    // floor height reaches this frame's re-anchor test. It runs before the clipmap origin update, whose teleport reset drops
    // the probe cubes and the measured floor after this readback. A valid readback updates the measured floor to the highest
    // valid slot median (water versus surface, count at least 8), so a sea bed under a harbour cannot pull the probe below
    // the water surface.
    if (state.probe_floor != nullptr && state.probe_floor_uav != nullptr && state.probe_floor_staging != nullptr) {
      if (state.probe_floor_pending) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(context->Map(state.probe_floor_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT,
                                   &mapped))) {
          const float* slots = static_cast<const float*>(mapped.pData);
          const uint32_t surface_count = static_cast<uint32_t>(std::max(0.f, std::round(slots[2])));
          const uint32_t water_count = static_cast<uint32_t>(std::max(0.f, std::round(slots[6])));
          const uint32_t near_surface_count = static_cast<uint32_t>(std::max(0.f, std::round(slots[3])));
          float measured = 0.f;
          bool measured_valid = false;
          if (surface_count >= 8u) {
            measured = slots[0];
            measured_valid = true;
          }
          if (water_count >= 8u) {
            const float water = slots[4];
            measured = measured_valid ? std::max(measured, water) : water;
            measured_valid = true;
          }
          if (near_surface_count >= 4u) {
            measured = measured_valid ? std::max(measured, slots[1]) : slots[1];
            measured_valid = true;
          }
          if (measured_valid) {
            state.probe_floor_y = measured;
            state.probe_floor_valid = true;
          }
          state.probe_floor_surface_count = surface_count;
          state.probe_floor_water_count = water_count;
          state.probe_floor_refl_count = static_cast<uint32_t>(std::max(0.f, std::round(slots[8])));
          context->Unmap(state.probe_floor_staging, 0u);
          state.probe_floor_pending = false;
        }
      }
      if (!state.probe_floor_pending) {
        context->CopyResource(state.probe_floor_staging, state.probe_floor);
        state.probe_floor_pending = true;
      }
      const FLOAT zero[4] = {0.f, 0.f, 0.f, 0.f};
      context->ClearUnorderedAccessViewFloat(state.probe_floor_uav, zero);
    }
    const uint32_t debug_view = static_cast<uint32_t>(std::clamp(
        std::lround(std::isfinite(g_debug_view) ? g_debug_view : 0.f), 0L, 255L));
    const bool debug_needs_probe = debug_view == static_cast<uint32_t>(WrvDebugView::PROBE_COVERAGE)
        || debug_view == static_cast<uint32_t>(WrvDebugView::PROBE_PANORAMA)
        || debug_view == static_cast<uint32_t>(WrvDebugView::PROBE_COLOUR);
    const bool saw_reflective = state.probe_floor_refl_count > 0u || state.probe_floor_water_count > 0u
        || state.prev_water_refl_active || state.prev_forward_refl_draws > 0u || debug_needs_probe;
    if (saw_reflective) {
      state.refl_visible_hold_frames = 30u;
    } else if (state.refl_visible_hold_frames > 0u) {
      state.refl_visible_hold_frames -= 1u;
    }
    const bool reflective_visible = state.refl_visible_hold_frames > 0u;
    const bool need_voxels = GiActive() || AoActive() || ReflectionsActive() || (debug_view != 0u);
    const bool need_refl_probe = ReflectionsActive() && g_refl_probe >= 0.5f
        && (reflective_visible || !state.probe_front_valid || state.probe_fill_active);
    const bool need_static_cache = (need_voxels || need_refl_probe) && g_wrv_static_mesh_cache >= 0.5f;
    const bool unculled_enabled = g_wrv_unculled_instance_capture >= 0.5f;
    const bool need_unculled = ((need_refl_probe && state.probe_fill_active)
                                || (need_voxels && state.recapture_wave_active && state.recapture_burst))
        && unculled_enabled;
    falcom_capture::PublishWrvDemand(need_voxels, need_refl_probe, need_static_cache, need_unculled,
                                     reflective_visible, unculled_enabled);
    falcom_capture::SetProbeBurstActive(need_refl_probe && state.probe_fill_active);
    ClearFrameOctantMask(context);
    if (need_voxels) {
      UpdateClipmapOrigins(context, render.camera_pos);
      UploadClipmapConstants(context);
    }
    // M3.22: the probe's fill state machine runs after the clipmap has settled its origins, because the camera position and a
    // teleport invalidation both come from that update.
    const float* camera_forward = render.view_proj_valid ? &render.view_proj[12u] : nullptr;
    UpdateReflectionProbe(device, context, render.camera_pos, camera_forward);
    // Re-publish unculled demand after UpdateReflectionProbe in case a new probe fill just started this frame.
    const bool need_unculled_post = ((need_refl_probe && state.probe_fill_active)
                                     || (need_voxels && state.recapture_wave_active && state.recapture_burst))
        && unculled_enabled;
    falcom_capture::PublishWrvDemand(need_voxels, need_refl_probe, need_static_cache, need_unculled_post,
                                     reflective_visible, unculled_enabled);
    falcom_capture::SetProbeBurstActive(need_refl_probe && state.probe_fill_active);
  }
  if (render.depth_w != 0u && render.depth_h != 0u
      && (state.screen_w != render.depth_w || state.screen_h != render.depth_h || state.radiance_tex == nullptr)) {
    UnbindDebug(context);
    UnbindGi(context);
    UnbindSpec(context);
    CreateScreenResources(device, context, render.depth_w, render.depth_h);
    UploadClipmapConstants(context);
  }
  // The debug target follows the requested view rather than the tier: Off releases it, a view allocates it once.
  EnsureDebugTarget(device, context, RequestedDebugView() != 0u);
  device->Release();

  const uint32_t ps_hash = observed->EnsurePixelShaderHash();
  if (IsSupportedLightingHash(g_game_profile, ps_hash)) {
    // The lighting draw is the only consumer of t51/t53, and the passes run from its own draw hook (OnLightingDraw),
    // after this call has refreshed the frame state and resources they need.
    return;
  }

  observed->EnsureShaderPipelines();
  const uint64_t vertex_pipeline = observed->vertex_pipeline;
  const uint64_t pixel_pipeline = observed->pixel_pipeline;
  internal::VertexShaderInfo vertex = {};
  internal::PixelShaderInfo pixel = {};
  bool pixel_known = false;
  {
    const std::shared_lock lock(internal::g_shaders.mutex);
    if (const auto found = internal::g_shaders.vertex.find(vertex_pipeline); found != internal::g_shaders.vertex.end()) {
      vertex = found->second;
    }
    if (const auto found = internal::g_shaders.pixel.find(pixel_pipeline); found != internal::g_shaders.pixel.end()) {
      pixel = found->second;
      pixel_known = true;
    }
  }

  observed->EnsureRenderTargets();
  const auto& rtvs = observed->rtvs;
  ID3D11DepthStencilView* dsv = observed->dsv;
  const uint32_t rtv_count = observed->rtv_count;

  // M3.24p: Kai's half-res forward water Pass 1 (indexed, before any water SSR trace) is reissued with one WRV pixel
  // shader that computes the procedural wave normal Pass 1 discards, into the half-res wave normal texture
  // wrv_water_trace reads at t6. The game's vertex shader, input assembly, viewport, rasterizer, b0 and b5 stay bound;
  // only the pixel shader and output state are swapped and restored. M3.24q: Pass 1 carries three RTVs without motion
  // vectors and four (with an upgraded RTV0 format) with them, so require at least three RTVs and an RTV0 that matches
  // the water layer or the screen's half-res range; indirect draws are reissued through the game's arguments buffer.
  if (g_game_profile == WrvGameProfile::Kai && ReflectionsActive() && g_refl_apply_water >= 0.5f
      && g_refl_water_wave_strength > 0.f && pixel_known && pixel.water_wave_compatible
      && !state.water_refl_active) {
    if (state.water_wave_normal_ps == nullptr) {
      if (state.water_wave_draws == 0u) state.water_wave_reason = "no_ps";
    } else if (!call.indexed || (call.indirect && call.arguments == nullptr) || dsv == nullptr
        || rtv_count < 3u || rtvs[0] == nullptr || rtvs[1] == nullptr || rtvs[2] == nullptr) {
      if (state.water_wave_draws == 0u) {
        state.water_wave_reason = std::format("rtv{}_dsv{}", rtv_count, dsv != nullptr ? 1u : 0u);
      }
    } else {
      ID3D11Resource* rtv0_resource = nullptr;
      rtvs[0]->GetResource(&rtv0_resource);
      D3D11_TEXTURE2D_DESC rtv0_desc = {};
      bool rtv0_tex2d = false;
      if (rtv0_resource != nullptr) {
        D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        rtv0_resource->GetType(&dimension);
        if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
          static_cast<ID3D11Texture2D*>(rtv0_resource)->GetDesc(&rtv0_desc);
          rtv0_tex2d = true;
        }
        rtv0_resource->Release();
      }
      const bool matches_water_layer = state.water_w > 0u && state.water_h > 0u
          && rtv0_desc.Width == state.water_w && rtv0_desc.Height == state.water_h;
      const bool half_res = state.screen_w > 0u && rtv0_desc.Width > state.screen_w / 4u
          && rtv0_desc.Width < state.screen_w;
      if (rtv0_tex2d && rtv0_desc.Width > 0u && rtv0_desc.Height > 0u
          && (matches_water_layer || half_res)) {
        if (state.water_wave_normal.texture == nullptr || state.water_wave_w != rtv0_desc.Width
            || state.water_wave_h != rtv0_desc.Height) {
          ID3D11Device* wave_device = nullptr;
          context->GetDevice(&wave_device);
          if (wave_device != nullptr) {
            WrvBackendState::WrvScreenTexture wave = {};
            ID3D11RenderTargetView* wave_rtv = nullptr;
            const D3D11_TEXTURE2D_DESC wave_desc = {
                .Width = rtv0_desc.Width,
                .Height = rtv0_desc.Height,
                .MipLevels = 1u,
                .ArraySize = 1u,
                .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
                .SampleDesc = {.Count = 1u, .Quality = 0u},
                .Usage = D3D11_USAGE_DEFAULT,
                .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
            };
            HRESULT result = wave_device->CreateTexture2D(&wave_desc, nullptr, &wave.texture);
            if (SUCCEEDED(result)) result = wave_device->CreateShaderResourceView(wave.texture, nullptr, &wave.srv);
            if (SUCCEEDED(result)) result = wave_device->CreateRenderTargetView(wave.texture, nullptr, &wave_rtv);
            if (SUCCEEDED(result)) {
              const uint64_t old_bytes = static_cast<uint64_t>(state.water_wave_w) * state.water_wave_h * 8u;
              ReleaseCom(state.water_wave_normal_rtv);
              ReleaseWrvScreenTexture(state.water_wave_normal);
              state.water_refl_bytes =
                  state.water_refl_bytes >= old_bytes ? state.water_refl_bytes - old_bytes : 0u;
              state.vram_bytes = state.vram_bytes >= old_bytes ? state.vram_bytes - old_bytes : 0u;
              state.water_wave_normal = wave;
              state.water_wave_normal_rtv = wave_rtv;
              state.water_wave_w = rtv0_desc.Width;
              state.water_wave_h = rtv0_desc.Height;
              const uint64_t new_bytes = static_cast<uint64_t>(rtv0_desc.Width) * rtv0_desc.Height * 8u;
              state.water_refl_bytes += new_bytes;
              state.vram_bytes += new_bytes;
              state.water_wave_cleared = false;
            } else {
              ReleaseCom(wave_rtv);
              ReleaseWrvScreenTexture(wave);
            }
            wave_device->Release();
          }
        }
        if (state.water_wave_normal_rtv != nullptr) {
          const FLOAT blend_zero[4] = {0.f, 0.f, 0.f, 0.f};
          if (!state.water_wave_cleared) {
            context->ClearRenderTargetView(state.water_wave_normal_rtv, blend_zero);
            state.water_wave_cleared = true;
          }
          ID3D11PixelShader* saved_ps = nullptr;
          std::array<ID3D11ClassInstance*, 1> saved_class_instances = {};
          UINT saved_class_instance_count = 1u;
          context->PSGetShader(&saved_ps, saved_class_instances.data(), &saved_class_instance_count);
          ID3D11BlendState* saved_blend_state = nullptr;
          FLOAT saved_blend_factor[4] = {};
          UINT saved_sample_mask = 0u;
          context->OMGetBlendState(&saved_blend_state, saved_blend_factor, &saved_sample_mask);
          ID3D11DepthStencilState* saved_depth_state = nullptr;
          UINT saved_stencil_reference = 0u;
          context->OMGetDepthStencilState(&saved_depth_state, &saved_stencil_reference);
          context->OMSetRenderTargets(1u, &state.water_wave_normal_rtv, dsv);
          context->OMSetBlendState(nullptr, blend_zero, 0xFFFFFFFFu);
          context->OMSetDepthStencilState(
              internal::g_render.depth_inverted ? state.water_wave_depth_ge : state.water_wave_depth_le, 0u);
          context->PSSetShader(state.water_wave_normal_ps, nullptr, 0u);
          if (call.indirect) {
            context->DrawIndexedInstancedIndirect(call.arguments, call.arguments_offset);
          } else {
            context->DrawIndexedInstanced(call.count, call.instance_count, call.first,
                                          static_cast<INT>(call.vertex_offset), call.first_instance);
          }
          context->PSSetShader(saved_ps, saved_class_instances.data(), saved_class_instance_count);
          context->OMSetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), dsv);
          context->OMSetBlendState(saved_blend_state, saved_blend_factor, saved_sample_mask);
          context->OMSetDepthStencilState(saved_depth_state, saved_stencil_reference);
          if (saved_ps != nullptr) saved_ps->Release();
          for (auto* instance : saved_class_instances) {
            if (instance != nullptr) instance->Release();
          }
          if (saved_blend_state != nullptr) saved_blend_state->Release();
          if (saved_depth_state != nullptr) saved_depth_state->Release();
          state.water_wave_draws += 1u;
          state.water_wave_reason = "ok";
        }
      } else if (state.water_wave_draws == 0u) {
        state.water_wave_reason = std::format("size_{}x{}_fmt{}", rtv0_desc.Width, rtv0_desc.Height,
                                              static_cast<uint32_t>(rtv0_desc.Format));
      }
    }
  }

  // Shadow casters must be rigid and non-character: a skinned draw re-issued from a stale pose bakes a permanent grey
  // trail where the character used to stand, and an alpha-tested caster would need its mask to be voxelized correctly.
  const bool shadow = dsv != nullptr && vertex.view == falcom_world::contract::VsView::Light
      && vertex.vs_class == falcom_world::contract::VsClass::Rigid && !vertex.character_attached
      && (pixel_pipeline == 0u || (pixel_known && !pixel.alpha_tested && !pixel.non_static_caster));
  const bool camera_gbuffer = dsv != nullptr && vertex.view == falcom_world::contract::VsView::Camera && rtv_count >= 2u;
  const bool gbuffer = camera_gbuffer && vertex.vs_class == falcom_world::contract::VsClass::Rigid
      && !vertex.character_attached && pixel_known && !pixel.alpha_tested && !pixel.non_static_caster;
  // Foliage leaves cast shadows through a pixel shader that does not identify them, so the caster identity is learned from
  // the camera draws instead: the (vertex buffer 0, index buffer) pair of a camera draw drawn by a foliage pixel shader is
  // a leaf caster, every other rigid camera draw a solid one.
  const bool single_draw = !call.indirect || call.indirect_draw_count == 1u;
  const bool foliage_camera = camera_gbuffer
      && !g_foliage_pixel_shaders.empty() && g_foliage_pixel_shaders.contains(ps_hash);
  const bool learn = camera_gbuffer && single_draw;
  const bool capturable = (shadow || gbuffer) && single_draw;
  // The one IA read serves the learner, the capture key and any other consumer of ObservedDraw.
  WrvIaBuffers ia = {};
  if (learn || capturable) {
    observed->EnsureIaBuffers();
    ia.vertex = observed->vertex_buffer;
    ia.vertex_stride = observed->vertex_stride;
    ia.vertex_offset = observed->vertex_offset;
    ia.index = observed->index_buffer;
    ia.index_offset = observed->index_offset;
  }
  const uint64_t ia_pair = falcom_extended_shadows::MixKey64(ia.vertex, ia.index);
  if (learn) {
    // A scene with more distinct draw identities than the cap forgets and relearns instead of growing without bound.
    if (state.foliage_draw_pairs.size() >= kMaxFoliagePairEntries
        || state.solid_draw_pairs.size() >= kMaxFoliagePairEntries) {
      state.foliage_draw_pairs.clear();
      state.solid_draw_pairs.clear();
      state.foliage_ambiguous_pairs = 0u;
    }
    if (foliage_camera) {
      if (state.foliage_draw_pairs.insert(ia_pair).second && state.solid_draw_pairs.contains(ia_pair)) {
        state.foliage_ambiguous_pairs += 1u;
      }
    } else if (vertex.vs_class == falcom_world::contract::VsClass::Rigid) {
      if (state.solid_draw_pairs.insert(ia_pair).second && state.foliage_draw_pairs.contains(ia_pair)) {
        state.foliage_ambiguous_pairs += 1u;
      }
    }
  }
  const bool exclusion = g_ao_exclude_foliage >= 0.5f;
  // A camera draw that a foliage shader painted is never re-issued while the exclusion runs, and a shadow draw whose
  // identity is foliage-only is skipped too. The pairs are learned by camera draws, which run after the shadow draws, so
  // the frame a restart happened still has the empty set and admits no shadow capture at all.
  const bool shadow_learning_stale = state.recapture_burst && state.frame_index == state.recapture_wave_start_frame;
  bool capture = capturable;
  if (exclusion && gbuffer && foliage_camera) {
    capture = false;
    state.frame_foliage_skipped_camera += 1u;
  } else if (exclusion && shadow
             && (shadow_learning_stale
                 || (state.foliage_draw_pairs.contains(ia_pair)
                     && !state.solid_draw_pairs.contains(ia_pair)))) {
    capture = false;
    state.frame_foliage_skipped_shadow += 1u;
  }
  const falcom_capture::FrameDemand frame_demand = falcom_capture::CurrentFrameDemand();
  if (capture && (frame_demand.need_voxels || frame_demand.need_refl_probe)) {
    SavedReplayPipelineState shared_saved_state;
    PendingStaticCacheCapture pending_static_cache;
    if (frame_demand.need_voxels) {
      CaptureStaticDraw(context, call, ia, vertex, shadow, pixel_known && pixel.has_tex1,
                        &shared_saved_state, frame_demand.need_refl_probe, &pending_static_cache);
    }
    // M3.22/M5: match the voxelizer's foliage exclusion so alpha-tested foliage/billboard quads without alpha-discard
    // do not rasterize as solid opaque rectangles in the reflection probe.
    if (frame_demand.need_refl_probe) {
      CaptureProbeDraw(context, call, ia, vertex, shadow, pixel_known && pixel.has_tex1,
                       &shared_saved_state, &pending_static_cache);
    }
    // Restore the game's pipeline state once after both replays so static_cache capture sees original bindings.
    shared_saved_state.Restore();
    if (pending_static_cache.requested) {
      ID3D11Device* cache_device = nullptr;
      context->GetDevice(&cache_device);
      if (cache_device != nullptr) {
        const uint32_t max_entries = static_cast<uint32_t>(std::clamp(
            std::lround(std::isfinite(g_wrv_static_mesh_cache_max) ? g_wrv_static_mesh_cache_max : 512.f), 64L, 2048L));
        if (call.indirect) {
          ID3D11ShaderResourceView* unculled_srv = nullptr;
          uint32_t unculled_instances = 0u;
          if (g_wrv_unculled_instance_capture >= 0.5f && call.arguments != nullptr) {
            instance_cull::TryResolveUnculledForDraw(call.arguments, &unculled_srv, &unculled_instances);
          }
          static_cache::CaptureIndirectDraw(cache_device, context, state.frame_index, pending_static_cache.key,
                                            call.indexed, call.arguments, call.arguments_offset, unculled_srv,
                                            unculled_instances, shadow, vertex.scene_cb_slot, vertex.shadow_cb_slot,
                                            max_entries, pending_static_cache.uv_slot,
                                            pixel_known && pixel.has_tex1);
          if (unculled_srv != nullptr) unculled_srv->Release();
        } else {
          static_cache::CaptureDraw(cache_device, context, state.frame_index, pending_static_cache.key, call.indexed,
                                    call.count, call.instance_count, call.first,
                                    static_cast<int32_t>(call.vertex_offset), call.first_instance, shadow,
                                    vertex.scene_cb_slot, vertex.shadow_cb_slot, max_entries,
                                    state.static_cache_copy_cs, pending_static_cache.uv_slot,
                                    pixel_known && pixel.has_tex1);
        }
        state.static_cache_frame_captures += 1u;
        cache_device->Release();
      }
    }
  }
  if (frame_demand.need_voxels && state.recapture_wave_active && frame_demand.need_static_cache
      && state.frame_reissues < 16u
      && state.static_cache_last_voxel_replay_frame != state.frame_index
      && state.dummy_rtv != nullptr && state.albedo_uav != nullptr
      && state.normal_uav != nullptr && state.octant_raw_uav != nullptr) {
    state.static_cache_last_voxel_replay_frame = state.frame_index;
    SavedReplayIaVsState saved_ia_vs;
    saved_ia_vs.Save(context);
    static_cache::ReplayForVoxel(
        context, state.capture_wave_epoch, 16u, 100000u,
        [&](const static_cache::StaticMeshEntry& entry) {
          ID3D11Buffer* scene_cb = (!entry.from_shadow && entry.scene_cb_slot >= 0
                                    && entry.scene_cb_slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT)
              ? entry.vs_cbs[static_cast<size_t>(entry.scene_cb_slot)]
              : nullptr;
          const internal::DrawCall replay_call = {
              .indexed = entry.indexed,
              .indirect = entry.indirect,
              .count = entry.count,
              .instance_count = entry.instance_count,
              .first = entry.first,
              .vertex_offset = static_cast<uint32_t>(entry.vertex_offset),
              .first_instance = entry.first_instance,
              .arguments = entry.indirect ? static_cache::GetIndirectArgsPool() : nullptr,
              .arguments_offset = entry.indirect ? (entry.indirect_args_slot * static_cache::kIndirectArgsStrideBytes) : 0u,
          };
          const WrvReplayDraw voxelize_draw = {
              .geometry_shader = entry.from_shadow ? state.voxelize_shadow_gs : state.voxelize_camera_gs,
              .pixel_shader = state.voxelize_ps,
              .render_target = state.dummy_rtv,
              .uavs = {state.albedo_uav, state.normal_uav, state.octant_raw_uav},
              .uav_count = 3u,
              .rasterizer = state.voxel_rasterizer,
              .depth_state = state.voxel_depth_state,
              .blend_state = state.voxel_blend_state,
              .constants = state.clipmap_cb,
              .constants_slot = 11u,
              .size = std::max(state.grid[0], state.grid[2]),
          };
          ReplayStaticDraw(context, replay_call, entry.from_shadow, entry.shadow_cb_slot, scene_cb, voxelize_draw);
        });
    saved_ia_vs.Restore(context);
  }
  if (scene_dump::CurrentPhase() == scene_dump::Phase::Capturing && single_draw) {
    const bool dump_draw = capturable || camera_gbuffer
        || (vertex.view == falcom_world::contract::VsView::Camera && vertex.scene_cb_slot >= 0);
    if (dump_draw) {
      scene_dump::DrawCategory category = scene_dump::DrawCategory::Other;
      if (shadow) {
        category = scene_dump::DrawCategory::Shadow;
      } else if (foliage_camera) {
        category = scene_dump::DrawCategory::Foliage;
      } else if (camera_gbuffer && vertex.vs_class == falcom_world::contract::VsClass::Skinned) {
        category = scene_dump::DrawCategory::Skinned;
      } else if (camera_gbuffer && pixel_known && pixel.alpha_tested) {
        category = scene_dump::DrawCategory::AlphaTested;
      } else if (gbuffer) {
        category = scene_dump::DrawCategory::GBufferRigid;
      } else if (!camera_gbuffer) {
        category = scene_dump::DrawCategory::Forward;
      }
      ID3D11Device* dump_device = nullptr;
      context->GetDevice(&dump_device);
      if (dump_device != nullptr) {
        scene_dump::ObserveDraw(context, dump_device, shadow, foliage_camera, vertex, call, ps_hash,
                                state.identity_shadow_cb, state.probe_cb, category);
        dump_device->Release();
      }
    }
  }

  // rtvs and dsv are owned and released by falcom_capture::ObservedDraw.
}

inline void PollOctantReadback(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  if (state.octant_staging == nullptr) return;
  // The published mask and its decay feed the report and the debug view's compass, which reads the octant buffer directly
  // and therefore needs this poll's epoch reset; nothing in the WRV image path reads them. Diag-off frames skip the copy
  // and the Map unless the profiler is measuring, and the next diag-on frame polls again.
  if (!g_diag_enabled.load(std::memory_order_relaxed) && RequestedDebugView() == 0u && !profiler::Measuring()) return;
  if (!state.octant_map_pending) {
    const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u, .right = 8u, .bottom = 1u, .back = 1u};
    PassBegin(context, profiler::WrvGpuRow::COPY_OCTANT_READBACK);
    context->CopySubresourceRegion(state.octant_staging, 0u, 0u, 0u, 0u, state.octant_buffer, 0u, &box);
    PassEnd(context, profiler::WrvGpuRow::COPY_OCTANT_READBACK);
    state.octant_map_pending = true;
    return;
  }
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT result = context->Map(state.octant_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
  if (result == S_OK) {
    std::array<uint32_t, 2> words = {};
    std::memcpy(words.data(), mapped.pData, sizeof(words));
    state.octant_frame = words[0];
    // Decay: a sector stays published for two origin steps after the last draw that credited it, so a stationary camera
    // keeps its mask while a moving one loses coverage instead of latching it forever.
    const uint64_t epoch = state.clipmap_epoch;
    uint32_t decayed = 0u;
    for (uint32_t sector = 0u; sector < 8u; ++sector) {
      if ((words[1] & (1u << sector)) != 0u) state.octant_last_epoch[sector] = epoch;
      if (state.octant_last_epoch[sector] != 0u && epoch <= state.octant_last_epoch[sector] + 2u) {
        decayed |= 1u << sector;
      }
    }
    state.octant_clipmap = decayed;
    // The GPU word accumulates until it is cleared, so restart it whenever the clipmap epoch moved; the published mask
    // above already carries the two-epoch window.
    if (epoch != state.octant_readback_epoch) {
      state.octant_readback_epoch = epoch;
      state.octant_clipmap_reset = true;
    }
    context->Unmap(state.octant_staging, 0u);
  }
  state.octant_map_pending = false;
}

inline void PublishRuntimeStats() {
  WrvBackendState& state = g_backend;
  // Read the capture status before taking the stats lock: the capture worker takes its own publication lock and must
  // never be nested under the stats lock.
  const capture::CaptureStatus capture_status = capture::GetStatus();
  const std::unique_lock lock(g_runtime_stats.mutex);
  g_runtime_stats.tier =
      (state.backend_reason == WrvReasonCode::BACKEND_INIT_FAILED
       || state.backend_reason == WrvReasonCode::CUSTOM_VOLUME_INVALID)
          ? 0u
          : state.tier;
  g_runtime_stats.debug_view = RequestedDebugView();
  g_runtime_stats.internal_depth_w = state.screen_w;
  g_runtime_stats.internal_depth_h = state.screen_h;
  g_runtime_stats.cascade_count = state.cascade_count;
  for (uint32_t axis = 0u; axis < 3u; ++axis) {
    g_runtime_stats.grid[axis] = state.grid[axis];
  }
  for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
    g_runtime_stats.voxel_size[cascade] = state.voxel_size[cascade];
  }
  g_runtime_stats.max_reach_m = state.max_reach_m;
  g_runtime_stats.lamp_reach_m = state.cascade_count != 0u
      ? std::sqrt(static_cast<float>(state.grid[0]) * state.grid[0] + static_cast<float>(state.grid[1]) * state.grid[1]
                  + static_cast<float>(state.grid[2]) * state.grid[2])
          * 0.5f * state.voxel_size[state.cascade_count - 1u]
      : 0.f;
  if (state.cascade_count != 0u) {
    WrvCustomVolume active = {};
    active.cascade_count = static_cast<float>(state.cascade_count);
    active.grid_x = static_cast<float>(state.grid[0]);
    active.grid_y = static_cast<float>(state.grid[1]);
    active.grid_z = static_cast<float>(state.grid[2]);
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      active.voxel_size[cascade] = state.voxel_size[cascade];
    }
    g_runtime_stats.volume_bytes = EvaluateCustomVolume(active).vram_bytes;
  } else {
    g_runtime_stats.volume_bytes = 0u;
  }
  // Raw AO targets, the SH chain and the slim AO chain each add their own footprint; sh_pyramid_bytes already includes
  // the SH temporal history.
  g_runtime_stats.wrv_vram_bytes = state.vram_bytes + state.ao_denoise_bytes;
  g_runtime_stats.raw_bytes = state.raw_bytes;
  g_runtime_stats.ao_denoise_bytes = state.ao_denoise_bytes;
  g_runtime_stats.sh_pyramid_bytes = state.sh_pyramid_bytes;
  g_runtime_stats.gi_divisor = WrvGiDivisor();
  g_runtime_stats.ao_divisor = WrvAoDivisor();
  g_runtime_stats.gi_temporal_active = state.gi_temporal_active;
  g_runtime_stats.ao_temporal_active = state.ao_temporal_active;
  g_runtime_stats.gi_sh_active = state.sh_pyramid_bytes != 0u;
  g_runtime_stats.sky_light_active = g_sky_light >= 0.5f && state.sky_resolved.texture != nullptr;
  g_runtime_stats.sky_captured = state.sky_captured_frame == state.frame_index;
  g_runtime_stats.sky_skip_reason = state.sky_skip_reason;
  g_runtime_stats.sky_resets = state.sky_reset_count;
  g_runtime_stats.reflections_active = state.refl_guide_tex != nullptr;
  g_runtime_stats.reflections_bound = state.refl_bound_frame;
  g_runtime_stats.reflections_temporal_active = state.refl_temporal_active;
  g_runtime_stats.refl_divisor = WrvReflectionDivisor();
  g_runtime_stats.refl_env_face = state.refl_env_face;
  g_runtime_stats.refl_env_levels = state.refl_env_levels;
  g_runtime_stats.refl_bytes = state.refl_bytes;
  g_runtime_stats.refl_ssr_active = state.refl_ssr_active;
  g_runtime_stats.refl_ray_count = state.ssr_ray_count;
  const bool scene_calls_current = state.scene_call_frame == state.frame_index;
  g_runtime_stats.scene_call_count = scene_calls_current ? state.scene_call_count : 0u;
  g_runtime_stats.scene_copy_mips = state.scene_color_mips;
  for (uint32_t index = 0u; index < g_runtime_stats.scene_call_width.size(); ++index) {
    const bool valid = scene_calls_current && index < state.scene_call_count;
    g_runtime_stats.scene_call_width[index] = valid ? state.scene_call_w[index] : 0u;
    g_runtime_stats.scene_call_height[index] = valid ? state.scene_call_h[index] : 0u;
    g_runtime_stats.scene_call_format[index] = valid ? state.scene_call_format[index] : 0u;
    g_runtime_stats.scene_call_accepted[index] = valid && state.scene_call_accepted[index];
  }
  g_runtime_stats.reflections_water_active = state.water_refl_active;
  g_runtime_stats.reflections_water_bound = state.water_refl_bound;
  g_runtime_stats.refl_water_history_valid = state.water_temporal_history_valid;
  g_runtime_stats.refl_water_hook = state.water_hook;
  g_runtime_stats.refl_water_reason = state.water_reason;
  g_runtime_stats.water_wave_draws = state.water_wave_draws;
  g_runtime_stats.water_wave_reason = state.water_wave_reason;
  g_runtime_stats.refl_cache_on = state.refl_cache_buffer != nullptr;
  g_runtime_stats.refl_cache_entries = state.refl_cache_entries;
  g_runtime_stats.refl_cache_captured = state.refl_cache_frame == state.frame_index;
  g_runtime_stats.refl_cache_reason = state.refl_cache_reason;
  g_runtime_stats.refl_cache_bytes = state.refl_cache_bytes;
  const uint64_t probe_fill_frames =
      (state.probe_fill_active && state.frame_index >= state.probe_fill_start_frame)
          ? state.frame_index - state.probe_fill_start_frame
          : 0u;
  g_runtime_stats.refl_probe_active = state.probe_tex[0] != nullptr;
  g_runtime_stats.refl_probe_reason = state.probe_reason;
  g_runtime_stats.refl_probe_resolution = state.probe_resolution;
  g_runtime_stats.refl_probe_range = state.probe_range;
  g_runtime_stats.refl_probe_centre = state.probe_front_centre;
  g_runtime_stats.refl_probe_state =
      state.probe_fill_active ? "filling" : (state.probe_front_valid ? "ready" : "empty");
  g_runtime_stats.refl_probe_generation = state.probe_generation;
  g_runtime_stats.refl_probe_fill_frames = static_cast<uint32_t>(probe_fill_frames);
  g_runtime_stats.refl_probe_frame_captures = state.probe_frame_captures;
  g_runtime_stats.refl_probe_frame_deferred = state.probe_frame_deferred;
  g_runtime_stats.refl_probe_frame_triangles = state.probe_frame_triangles;
  g_runtime_stats.refl_probe_total_captures = state.probe_total_captures;
  g_runtime_stats.refl_probe_swaps = state.probe_swaps;
  g_runtime_stats.refl_probe_bytes = state.probe_bytes;
  g_runtime_stats.refl_probe_colour = state.probe_colour_tex[0] != nullptr;
  g_runtime_stats.refl_probe_colour_reason = state.probe_colour_reason;
  g_runtime_stats.refl_probe_floor_y = state.probe_floor_y;
  g_runtime_stats.refl_probe_floor_valid = state.probe_floor_valid;
  g_runtime_stats.refl_probe_floor_surface_count = state.probe_floor_surface_count;
  g_runtime_stats.refl_probe_floor_water_count = state.probe_floor_water_count;
  const static_cache::StaticCacheStats sc_stats = static_cache::GetStats();
  g_runtime_stats.static_mesh_cache_entries = sc_stats.entries;
  g_runtime_stats.static_mesh_cache_hits = sc_stats.hits;
  g_runtime_stats.static_mesh_cache_replayed_probe = sc_stats.replayed_probe;
  g_runtime_stats.static_mesh_cache_replayed_voxel = sc_stats.replayed_voxel;
  g_runtime_stats.static_mesh_cache_vram_mb = sc_stats.vram_bytes / (1024u * 1024u);
  const instance_cull::InstanceCullStats ic_stats = instance_cull::GetStats();
  g_runtime_stats.instance_cull_detected = ic_stats.detected ? 1u : 0u;
  g_runtime_stats.instance_cull_dispatches = ic_stats.dispatches_seen;
  g_runtime_stats.instance_cull_src_instances = ic_stats.src_instances;
  g_runtime_stats.instance_cull_vram_mb = ic_stats.vram_bytes / (1024u * 1024u);
  uint32_t active_extra_slots = 0u;
  for (uint32_t slot = 0u; slot < state.probe_extra_slots && slot < 4u; ++slot) {
    if (state.extra_probe_valid[slot]) active_extra_slots += 1u;
  }
  const bool remote_slot_active = g_wrv_multi_probe_remote >= 0.5f && state.probe_extra_slots >= 1u
      && state.extra_probe_valid[state.probe_extra_slots - 1u];
  g_runtime_stats.multi_probe_slots = state.probe_extra_slots;
  g_runtime_stats.multi_probe_active_slots = active_extra_slots;
  g_runtime_stats.multi_probe_remote_active = remote_slot_active;
  g_runtime_stats.multi_probe_remote_centre = remote_slot_active
      ? state.extra_probe_centres[state.probe_extra_slots - 1u]
      : std::array<float, 3>{};
  g_runtime_stats.forward_mode = WrvForwardMode();
  const bool forward_frame_current = g_forward.stats_frame == internal::g_render.frame;
  g_runtime_stats.forward_glass_exports = forward_frame_current ? g_forward.glass_exports : 0u;
  g_runtime_stats.forward_opaque_exports = forward_frame_current ? g_forward.opaque_exports : 0u;
  g_runtime_stats.forward_glass_traced = forward_frame_current ? g_forward.glass_traced : 0u;
  g_runtime_stats.forward_char_replayed = forward_frame_current ? g_forward.char_replayed : 0u;
  g_runtime_stats.forward_rtv0_match = forward_frame_current && g_forward.rtv0_matches_lighting_t0;
  g_runtime_stats.forward_dyn_vox_draws = forward_frame_current ? g_forward.dyn_vox_draws : 0u;
  g_runtime_stats.forward_tier2_albedo_hits = forward_frame_current ? g_forward.tier2_albedo_hits : 0u;
  g_runtime_stats.forward_bytes = g_forward.bytes;
  g_runtime_stats.forward_reason = g_forward.reason;
  g_runtime_stats.forward_glass_reason = g_forward.glass_reason;
  g_runtime_stats.forward_glass_flush_source = g_forward.glass_flush_source;
  g_runtime_stats.forward_glass_flush_ps = g_forward.glass_flush_ps;
  {
    auto& registry = falcom_world::contract::Registry();
    std::shared_lock registry_lock(registry.mutex);
    g_runtime_stats.forward_total = static_cast<uint32_t>(registry.forward_env_patch.size());
    uint32_t patched_count = 0u;
    for (const auto& [hash, status] : registry.forward_env_patch) {
      (void)hash;
      if (std::string_view(status).starts_with("patched")) {
        ++patched_count;
      }
    }
    g_runtime_stats.forward_patched = patched_count;
  }
  g_runtime_stats.forward_create_calls =
      falcom_world::contract::Registry().forward_env_create_calls.load(std::memory_order_relaxed);
  g_runtime_stats.foliage_exclusion = g_ao_exclude_foliage >= 0.5f;
  g_runtime_stats.foliage_pairs = static_cast<uint32_t>(state.foliage_draw_pairs.size());
  g_runtime_stats.foliage_ambiguous = state.foliage_ambiguous_pairs;
  g_runtime_stats.foliage_skipped_camera = state.frame_foliage_skipped_camera;
  g_runtime_stats.foliage_skipped_shadow = state.frame_foliage_skipped_shadow;
  g_runtime_stats.ao_isfast = g_ao_isfast >= 0.5f;
  g_runtime_stats.gi_sh_isfast = g_gi_sh_isfast >= 0.5f;
  g_runtime_stats.isfast_noise_bound = state.isfast_noise_bound;
  g_runtime_stats.lamp_check = state.lamp_check;
  g_runtime_stats.voxel_octants_frame = state.octant_frame;
  g_runtime_stats.voxel_octants_clipmap = state.octant_clipmap;
  g_runtime_stats.voxel_blend = g_voxel_blend;
  g_runtime_stats.voxel_blend_typed_load = state.typed_uav_load;
  g_runtime_stats.voxel_blend_active = state.voxel_blend_active;
  g_runtime_stats.inject_key =
      state.inject_key_cs != nullptr && state.inject_key_srv != nullptr && state.inject_key_uav != nullptr;
  g_runtime_stats.static_reissue_direct = state.total_reissue_direct;
  g_runtime_stats.static_reissue_indirect = state.total_reissue_indirect;
  g_runtime_stats.static_cache_hits = state.total_cache_hits;
  g_runtime_stats.static_shadow_dedup_hits = state.total_shadow_dedup;
  g_runtime_stats.lamp_cache_active = state.lamp_upload_count;
  g_runtime_stats.lamp_cache_map = static_cast<uint32_t>(state.lamp_map.size());
  // M2.4 lamp diagnostic: the ring is published oldest first, so the report reads one left-to-right poll history.
  for (uint32_t index = 0u; index < g_runtime_stats.lamp_lit_last16.size(); ++index) {
    const uint32_t source = (state.lamp_history_next + index) % static_cast<uint32_t>(state.lamp_lit_history.size());
    g_runtime_stats.lamp_lit_last16[index] = state.lamp_lit_history[source];
    g_runtime_stats.lamp_record_last16[index] = state.lamp_record_history[source];
  }
  // M2.4 spike recorder: same ring order, oldest first, only the entries that were filled.
  g_runtime_stats.spikes.average_ms = state.spike_average_ms;
  g_runtime_stats.spikes.spike_count = state.spike_count;
  g_runtime_stats.spikes.spike_cpu_over_2ms = state.spike_cpu_over_2ms;
  g_runtime_stats.spikes.count = state.spike_record_count;
  for (uint32_t index = 0u; index < state.spike_record_count; ++index) {
    const uint32_t oldest =
        state.spike_record_count < state.spike_records.size() ? 0u : state.spike_record_next;
    g_runtime_stats.spikes.frames[index] =
        state.spike_records[(oldest + index) % static_cast<uint32_t>(state.spike_records.size())];
  }
  g_runtime_stats.spikes.recent_count = state.spike_recent_count;
  const uint32_t recent_oldest = state.spike_recent_count < state.spike_recent.size()
      ? 0u
      : state.spike_recent_next;
  for (uint32_t index = 0u; index < state.spike_recent_count; ++index) {
    g_runtime_stats.spikes.recent_ms[index] =
        state.spike_recent[(recent_oldest + index) % static_cast<uint32_t>(state.spike_recent.size())];
  }
  g_runtime_stats.frame_reissue_direct = state.frame_reissues - state.frame_indirect_reissues;
  g_runtime_stats.frame_reissue_indirect = state.frame_indirect_reissues;
  g_runtime_stats.frame_cache_hits = state.frame_cache_hits;
  g_runtime_stats.frame_shadow_dedup_hits = state.frame_shadow_dedup_hits;
  // Direct draws report their exact triangle count; an indirect draw has no CPU-side count, so the report charges the
  // documented estimate per reissue. Neither value feeds the caps (see CaptureStaticDraw).
  g_runtime_stats.frame_reissue_triangles = state.frame_reissue_triangles
      + static_cast<uint64_t>(state.frame_indirect_reissues) * kIndirectTriangleEstimate;
  g_runtime_stats.frame_oversized_reissues = state.frame_oversized_reissues;
  g_runtime_stats.recapture_pending = state.recapture_pending;
  g_runtime_stats.tier_implied_by_debug = RequestedQualityTier() == 0u && EffectiveTier() != 0u;
  g_runtime_stats.ao_mode = static_cast<uint32_t>(RequestedAoMode());
  g_runtime_stats.backend_reason = state.backend_reason;
  g_runtime_stats.backend_status = state.backend_status;
  g_runtime_stats.lighting_bind_state = state.lighting_bind_state;
  g_runtime_stats.lighting_t51_actual = state.lighting_t51_actual;
  g_runtime_stats.lighting_t51_expected = state.lighting_t51_expected;
  g_runtime_stats.lighting_t53_actual = state.lighting_t53_actual;
  g_runtime_stats.lighting_t53_expected = state.lighting_t53_expected;
  g_runtime_stats.temporal_block = state.temporal_block;
  g_runtime_stats.capture = WrvCaptureSummary{
      .phase = capture::PhaseName(capture_status.phase),
      .view_index = capture_status.view_index,
      .enqueued = capture_status.enqueued_count,
      .saved = capture_status.saved_count,
      .failed = capture_status.failed_count,
      .error = capture_status.error,
  };
}

// ---------------------------------------------------------------- public callbacks

inline void OnObservedDraw(falcom_capture::ObservedDraw* observed) {
  if (observed == nullptr) return;
  const auto& call = observed->call;
  ObserveWrvDraw(observed, internal::DrawCall{
                               .indexed = call.IsIndexed(),
                               .indirect = call.IsIndirect(),
                               .count = call.count,
                               .instance_count = call.instance_count,
                               .first = call.first,
                               .vertex_offset = static_cast<uint32_t>(call.vertex_offset),
                               .first_instance = call.first_instance,
                               .arguments = call.arguments,
                               .arguments_offset = call.arguments_offset,
                               .indirect_draw_count = call.indirect_draw_count,
                           });
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t gx, uint32_t gy, uint32_t gz) {
  if (g_wrv_unculled_instance_capture < 0.5f || DesiredTier() == 0u || cmd_list == nullptr) return false;
  if (!falcom_capture::CurrentFrameDemand().AnyNeedsUnculled()) return false;
  if (!falcom_capture::CanUseUnculledIndirect()) {
    return false;
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return false;
  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (device == nullptr) return false;
  instance_cull::ObserveDispatch(device, context, g_backend.frame_index, gx, gy, gz);
  device->Release();
  return false;
}

inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  (void)device;
  static_cache::OnDestroyResource(resource.handle);
  instance_cull::OnDestroyResource(resource.handle);
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                      const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  // M2.4: the spike recorder closes the frame here, including the tier-off frame so a switch back to Off resets it.
  const std::chrono::steady_clock::time_point present_begin = std::chrono::steady_clock::now();
  WrvBackendState& state = g_backend;
  // M4.2h: release un-replayed forward draw captures every frame and free forward VRAM as soon as the mode is Off.
  ClearForwardDraws();
  ClearForwardGlassDraws();
  if (WrvForwardMode() == 0u && g_forward.bytes > 0u) {
    ReleaseForwardResources();
  }
  // M2.10: the profiler frame inputs are read before UpdateSpikeRecorder clears spike_frame for the next frame.
  profiler::WrvProfilerFrameInputs profiler_inputs = {};
  const auto read_cpu_rows = [&state, &profiler_inputs]() {
    profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::DRAW_OBSERVATION)] = state.spike_frame.observe_us;
    profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::STATIC_REISSUE)] = state.spike_frame.reissue_us;
    profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::LIGHTING_SETUP)] = state.spike_frame.lighting_us;
    profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::SKY_CAPTURE_HOST)] =
        state.spike_frame.sky_capture_us;
    profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::CLIPMAP_ORIGIN)] = state.spike_frame.clipmap_us;
    profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::CONSTANT_UPLOADS)] =
        state.spike_frame.constant_uploads_us;
    profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::LAMP_POLL)] = state.spike_frame.lamp_poll_us;
  };
  const uint64_t draws_observed = internal::g_render.draws_observed;
  double relight_slices = 0.0;
  for (uint32_t slices : state.frame_relight_slices) relight_slices += static_cast<double>(slices);
  profiler_inputs.counters = {
      .draws_observed = static_cast<double>(draws_observed - state.profiler_last_draws_observed),
      .reissue_direct = static_cast<double>(state.frame_reissues - state.frame_indirect_reissues),
      .reissue_indirect = static_cast<double>(state.frame_indirect_reissues),
      .reissue_triangles = static_cast<double>(state.frame_reissue_triangles),
      .wave_active = state.recapture_wave_active ? 1.0 : 0.0,
      .origin_steps = static_cast<double>(state.frame_origin_steps),
      .relight_slices = relight_slices,
      .relight_slices_per_cascade = {},
      .lamps_uploaded = static_cast<double>(state.lamp_upload_count),
      .octants_occupied = static_cast<double>(std::popcount(state.octant_clipmap)),
      .mips_refreshed = static_cast<double>(state.frame_mips_refreshed),
  };
  for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
    profiler_inputs.counters.relight_slices_per_cascade[cascade] =
        static_cast<double>(state.frame_relight_slices[cascade]);
  }
  state.profiler_last_draws_observed = draws_observed;
  const uint32_t volume_depth = state.grid[2] * state.cascade_count;
  const uint32_t bounce_width = std::max(1u, state.grid[0] / kWrvAnisoMipDivisor);
  const uint32_t bounce_height = std::max(1u, state.grid[1] / kWrvAnisoMipDivisor);
  const uint32_t bounce_depth = std::max(1u, state.grid[2] / kWrvAnisoMipDivisor) * state.cascade_count;
  const auto megabytes = [](uint64_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); };
  profiler_inputs.memory_mb = {
      megabytes(Bytes3D(state.grid[0], state.grid[1], volume_depth, 1u, 4u) * 2u),
      megabytes(Bytes3D(state.grid[0], state.grid[1], volume_depth, kWrvAnisoMipCount, 8u) * kWrvFaceCount),
      megabytes(Bytes3D(bounce_width, bounce_height, bounce_depth, 1u, 8u) * kWrvFaceCount),
      megabytes(state.ao_denoise_bytes),
      megabytes(state.sh_pyramid_bytes),
      megabytes(state.sky_bytes + state.sky_open_bytes),
      megabytes(state.raw_bytes),
      megabytes(state.refl_bytes + state.refl_ssr_bytes + state.scene_color_bytes + state.water_refl_bytes),
      megabytes(state.refl_cache_bytes),
      megabytes(state.probe_bytes),
      megabytes(state.vram_bytes + state.ao_denoise_bytes),
  };
  profiler_inputs.frame_gpu_ms = internal::g_render.total_ms;
  // The debug-view capture runs before the tier gate: a cold capture starts from Off and needs the swapchain readback
  // even while WRV has released every resource. It also runs before ReShade draws its overlay, so the PNGs stay clean.
  capture::OnPresent(queue, swapchain, state.recapture_wave_active || state.recapture_pending,
                     internal::g_render.frame);
  scene_dump::OnPresent();
  if (DesiredTier() == 0u) {
    if ((state.t53_bound || state.t51_bound || state.t52_bound) && queue != nullptr) {
      if (auto* immediate = queue->get_immediate_command_list(); immediate != nullptr) {
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
        if (context != nullptr) {
          UnbindDebug(context);
          UnbindGi(context);
          UnbindSpec(context);
        }
      }
      state.t53_bound = false;
      state.t51_bound = false;
      state.t52_bound = false;
    }
    if (state.tier != 0u) ReleaseAll(state);
    state.failed_tier = 0u;
    WriteFlag(g_flag_targets.enabled, 0.f);
    WriteFlag(g_flag_targets.debug_bound, 0.f);
    WriteFlag(g_flag_targets.gi_bound, 0.f);
    WriteFlag(g_flag_targets.fill_replace, 0.f);
    WriteFlag(g_flag_targets.char_ambient_replace, 0.f);
    WriteFlag(g_flag_targets.ao_bound, 0.f);
    WriteFlag(g_flag_targets.char_ao, 0.f);
    WriteFlag(g_flag_targets.ao_mode, 0.f);
    WriteFlag(g_flag_targets.spec_bound, 0.f);
    WriteFlag(g_flag_targets.water_bound, 0.f);
    WriteFlag(g_flag_targets.water_insert, 0.f);
    state.refl_bound_frame = false;
    read_cpu_rows();
    UpdateSpikeRecorder(state, present_begin);
    profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::PRESENT_WORK)] = state.spike_last_present_us;
    profiler_inputs.frame_time_ms = state.spike_last_interval_ms;
    PublishRuntimeStats();
    profiler::EndFrame(nullptr, profiler_inputs);
    return;
  }
  auto* immediate = queue != nullptr ? queue->get_immediate_command_list() : nullptr;
  auto* context = immediate != nullptr
      ? reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()))  // NOLINT(performance-no-int-to-ptr)
      : nullptr;
  // Backstop: the lighting draw itself unbinds t51/t53 (OnLightingDrawn), so this only covers a frame whose lighting draw
  // never arrived. No binding may survive into the next frame's pre-lighting passes.
  if (context != nullptr) {
    UnbindGi(context);
    UnbindDebug(context);
    UnbindSpec(context);
  }
  if (context != nullptr && state.tier != 0u) {
    // The lamp poll is timed separately because it is the one present cost the spike recorder must be able to attribute
    // on its own: a cache parse of the whole lit table is invisible inside the present total.
    const auto lamp_poll_begin = std::chrono::steady_clock::now();
    PollLampReadback(context);
    state.spike_frame.lamp_poll_us +=
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - lamp_poll_begin).count();
    // PollOctantReadback decides for itself: the report needs it with the log on, the debug view's compass reads the
    // octant buffer directly and needs it while a view is selected.
    PollOctantReadback(context);
  }
  // A requested tier whose resources never came up (unsupported game or a failed creation) still publishes, with
  // tier 0 plus the latched backend_reason/backend_status, instead of silently looking like Off.
  read_cpu_rows();
  UpdateSpikeRecorder(state, present_begin);
  profiler_inputs.cpu_us[static_cast<size_t>(profiler::WrvCpuRow::PRESENT_WORK)] = state.spike_last_present_us;
  profiler_inputs.frame_time_ms = state.spike_last_interval_ms;
  PublishRuntimeStats();
  profiler::EndFrame(context, profiler_inputs);
}

inline void OnDestroyDevice(reshade::api::device* device) {
  (void)device;
  capture::OnDestroyDevice();
  scene_dump::OnDestroyDevice();
  profiler::OnDestroyDevice();
  ReleaseAll(g_backend);
  WriteFlag(g_flag_targets.enabled, 0.f);
  WriteFlag(g_flag_targets.debug_bound, 0.f);
  WriteFlag(g_flag_targets.gi_bound, 0.f);
  WriteFlag(g_flag_targets.fill_replace, 0.f);
  WriteFlag(g_flag_targets.char_ambient_replace, 0.f);
  WriteFlag(g_flag_targets.ao_bound, 0.f);
  WriteFlag(g_flag_targets.char_ao, 0.f);
  WriteFlag(g_flag_targets.ao_mode, 0.f);
  WriteFlag(g_flag_targets.spec_bound, 0.f);
  WriteFlag(g_flag_targets.water_bound, 0.f);
  WriteFlag(g_flag_targets.water_insert, 0.f);
}

}  // namespace backend
}  // namespace falcom_wrv
