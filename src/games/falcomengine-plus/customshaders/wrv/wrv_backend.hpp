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
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <include/reshade.hpp>
#include <embed/shaders.h>

#include "../../../../utils/directx.hpp"
#include "../../../../utils/shader.hpp"
#include "../../world/contract/shader_contract.hpp"
#include "./wrv_capture.hpp"
#include "./wrv_report.hpp"
#include "./wrv_types.hpp"
#include "./wrv_voxelize_gs.hpp"

namespace falcom_wrv {
namespace backend {

inline constexpr uint32_t kPassVoxelize = 0u;
inline constexpr uint32_t kPassRadiance = 1u;
inline constexpr uint32_t kPassInject = 2u;
inline constexpr uint32_t kPassRelight = 3u;
inline constexpr uint32_t kPassMips = 4u;
inline constexpr uint32_t kPassDebug = 5u;
inline constexpr uint32_t kPassCount = 6u;

// Per-frame amortization budget for static voxelizer reissues. A steady camera re-issues nothing because every captured
// key stays valid for the current clipmap epoch. After an origin step the current epoch's set is re-queued (M1 has no CPU
// draw bounds, so no narrower invalidation is possible) in waves: a steady wave drains 48 draws / 250k direct triangles
// per frame, a burst wave (first activation, or a teleport of kWrvLampWipeMeters or more) 96 / 500k. Indirect draws have
// no CPU-side triangle count, so they are bounded by their own draw cap instead.
inline constexpr uint32_t kSteadyReissuesPerFrame = 48u;
inline constexpr uint32_t kSteadyIndirectReissuesPerFrame = 24u;
inline constexpr uint64_t kSteadyReissueTrianglesPerFrame = 250000u;
inline constexpr uint32_t kBurstReissuesPerFrame = 96u;
inline constexpr uint32_t kBurstIndirectReissuesPerFrame = 48u;
inline constexpr uint64_t kBurstReissueTrianglesPerFrame = 500000u;
// Telemetry only: an indirect draw's real triangle count needs a staging readback of its argument buffer, so the report
// charges this estimate per indirect reissue and the caps never use it.
inline constexpr uint64_t kIndirectTriangleEstimate = 6000u;
// The per-frame captured-key map keeps every key's last epoch; only entries this far behind can never be a hit again.
inline constexpr size_t kMaxCapturedEpochEntries = 8192u;
// Voxelizer GPU timing: one timestamp disjoint plus lazily created begin/end pairs per in-flight frame slot.
inline constexpr uint32_t kWrvVoxelizeTimingSlots = 4u;
inline constexpr uint32_t kWrvVoxelizeTimingMaxSamples = 128u;

struct WrvBackendState {
  uint32_t tier = 0u;
  uint32_t cascade_count = 0u;
  uint32_t grid[3] = {0u, 0u, 0u};
  float voxel_size[kMaxWrvCascades] = {};
  int32_t origin[kMaxWrvCascades][3] = {};
  bool origin_valid[kMaxWrvCascades] = {};
  uint64_t clipmap_epoch = 1u;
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
  std::array<ID3D11Texture3D*, kWrvFaceCount> face_tex = {};
  std::array<ID3D11ShaderResourceView*, kWrvFaceCount> face_srv = {};
  std::array<std::array<ID3D11UnorderedAccessView*, kWrvAnisoMipCount>, kWrvFaceCount> face_mip_uav = {};
  // Single-mip view of mip 0: the fused mip dispatch reads mip 0 while writing mips 1 and 2, and a whole-chain SRV would
  // overlap those UAV subresources, which D3D11 rejects.
  std::array<ID3D11ShaderResourceView*, kWrvFaceCount> face_mip0_srv = {};
  std::array<ID3D11Texture3D*, kWrvFaceCount> bounce_tex = {};
  std::array<ID3D11ShaderResourceView*, kWrvFaceCount> bounce_srv = {};
  std::array<ID3D11UnorderedAccessView*, kWrvFaceCount> bounce_uav = {};
  // Aniso mip amortization: cascades whose origin moved this frame (one bit per cascade) plus one rotating far cascade
  // are refreshed every frame; the rest keep their previous mips. aniso_far_cursor walks 1..cascade_count - 1.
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

  // Constant buffers and pipelines.
  ID3D11Buffer* clipmap_cb = nullptr;
  ID3D11Buffer* pass_cb = nullptr;
  ID3D11Buffer* radiance_cb = nullptr;
  ID3D11Buffer* identity_shadow_cb = nullptr;
  ID3D11Buffer* lamp_buffer = nullptr;
  ID3D11ShaderResourceView* lamp_srv = nullptr;
  ID3D11Buffer* lamp_staging = nullptr;
  uint32_t lamp_staging_bytes = 0u;  // Capacity high-water mark of the staging copy of the lamp buffer.
  uint32_t lamp_copied_bytes = 0u;   // ByteWidth of the last successful copy, i.e. the valid prefix in staging.
  ID3D11Buffer* octant_staging = nullptr;
  ID3D11GeometryShader* voxelize_shadow_gs = nullptr;
  ID3D11GeometryShader* voxelize_camera_gs = nullptr;
  ID3D11PixelShader* voxelize_ps = nullptr;
  ID3D11ComputeShader* radiance_cs = nullptr;
  ID3D11ComputeShader* clear_cs = nullptr;
  ID3D11ComputeShader* inject_cs = nullptr;
  ID3D11ComputeShader* relight_cs = nullptr;
  ID3D11ComputeShader* aniso_cs = nullptr;
  ID3D11ComputeShader* debug_cs = nullptr;
  ID3D11RasterizerState* voxel_rasterizer = nullptr;
  ID3D11DepthStencilState* voxel_depth_state = nullptr;
  ID3D11BlendState* voxel_blend_state = nullptr;
  ID3D11SamplerState* point_sampler = nullptr;

  // Static capture cache. Keys never include the DSV, its array slice or the shadow group.
  std::unordered_map<uint64_t, uint64_t> captured_epoch = {};
  std::unordered_set<uint64_t> frame_keys = {};
  uint32_t frame_reissues = 0u;
  uint32_t frame_indirect_reissues = 0u;
  uint32_t frame_oversized_reissues = 0u;
  uint32_t frame_cache_hits = 0u;
  uint32_t frame_shadow_dedup_hits = 0u;
  uint32_t frame_uncaptured_seen = 0u;
  uint64_t frame_reissue_triangles = 0u;
  // Recapture waves: a step re-queues the current epoch over several frames instead of clearing the cache outright.
  bool recapture_wave_active = false;
  bool recapture_pending = false;
  bool recapture_burst = false;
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

  std::array<internal::QueryTriple, kPassCount> pass_timings = {};
  WrvPassTimings timings = {};
  bool t53_bound = false;

  // Voxelizer timestamp pool: one disjoint plus one begin/end pair per reissued draw, per in-flight frame slot.
  struct VoxelizeTimingSlot {
    ID3D11Query* disjoint = nullptr;
    std::array<ID3D11Query*, kWrvVoxelizeTimingMaxSamples> begin = {};
    std::array<ID3D11Query*, kWrvVoxelizeTimingMaxSamples> end = {};
    uint32_t sample_count = 0u;
    bool open = false;
    bool pending = false;
  };
  std::array<VoxelizeTimingSlot, kWrvVoxelizeTimingSlots> voxelize_timings = {};
  // Index of the slot this frame writes, or kWrvVoxelizeTimingSlots when the frame has no open sample.
  uint32_t voxelize_timing_active = kWrvVoxelizeTimingSlots;

  uint64_t total_reissue_direct = 0u;
  uint64_t total_reissue_indirect = 0u;
  uint64_t total_cache_hits = 0u;
  uint64_t total_shadow_dedup = 0u;
};

inline WrvBackendState g_backend;
inline WrvGameProfile g_game_profile = WrvGameProfile::Unsupported;
inline float* g_flag_enabled = nullptr;
inline float* g_flag_debug_view = nullptr;
inline float* g_flag_debug_bound = nullptr;

inline void SetGameProfile(WrvGameProfile profile) { g_game_profile = profile; }

inline void SetShaderFlagTargets(float* enabled, float* debug_view, float* debug_bound) {
  g_flag_enabled = enabled;
  g_flag_debug_view = debug_view;
  g_flag_debug_bound = debug_bound;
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

// D3D11 treats a null array pointer with a non-zero count as a no-op, which leaves stale bindings behind. Every unbind in
// this backend passes one of these static null arrays instead.
inline ID3D11UnorderedAccessView* const kNullUavs[8] = {};
inline ID3D11ShaderResourceView* const kNullSrvs[16] = {};
inline ID3D11Buffer* const kNullCbs[14] = {};
inline ID3D11SamplerState* const kNullSamplers[1] = {};

// The compute-stage state a WRV dispatch can disturb: CS shader, b0/b11..b13, t0..t15, u0..u7 and s0. Save it before the
// first dispatch and restore it after the last one, so the game's own compute pass continues untouched and debug_uav is
// unbound before its texture is re-bound as t53.
struct SavedComputeState {
  ID3D11ComputeShader* shader = nullptr;
  std::array<ID3D11Buffer*, 14> constant_buffers = {};
  std::array<ID3D11ShaderResourceView*, 16> shader_resources = {};
  std::array<ID3D11UnorderedAccessView*, 8> unordered_access_views = {};
  ID3D11SamplerState* sampler = nullptr;

  void Save(ID3D11DeviceContext* context) {
    context->CSGetShader(&shader, nullptr, nullptr);
    context->CSGetConstantBuffers(0u, static_cast<UINT>(constant_buffers.size()), constant_buffers.data());
    context->CSGetShaderResources(0u, static_cast<UINT>(shader_resources.size()), shader_resources.data());
    context->CSGetUnorderedAccessViews(0u, static_cast<UINT>(unordered_access_views.size()),
                                      unordered_access_views.data());
    context->CSGetSamplers(0u, 1u, &sampler);
  }

  void Restore(ID3D11DeviceContext* context) {
    context->CSSetShader(shader, nullptr, 0u);
    context->CSSetConstantBuffers(0u, static_cast<UINT>(constant_buffers.size()), constant_buffers.data());
    context->CSSetUnorderedAccessViews(0u, static_cast<UINT>(unordered_access_views.size()),
                                       unordered_access_views.data(), nullptr);
    context->CSSetShaderResources(0u, static_cast<UINT>(shader_resources.size()), shader_resources.data());
    context->CSSetSamplers(0u, 1u, &sampler);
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
    if (sampler != nullptr) sampler->Release();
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

inline void ReleaseScreenResources(WrvBackendState& state) {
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
  ReleaseCom(state.octant_raw_uav);
  for (auto& uav : state.octant_clear_uav) ReleaseCom(uav);
  ReleaseCom(state.octant_srv);
  ReleaseCom(state.octant_buffer);
  ReleaseScreenResources(state);
  ReleaseCom(state.dummy_rtv);
  ReleaseCom(state.dummy_tex);

  ReleaseCom(state.voxelize_shadow_gs);
  ReleaseCom(state.voxelize_camera_gs);
  ReleaseCom(state.voxelize_ps);
  ReleaseCom(state.radiance_cs);
  ReleaseCom(state.clear_cs);
  ReleaseCom(state.inject_cs);
  ReleaseCom(state.relight_cs);
  ReleaseCom(state.aniso_cs);
  ReleaseCom(state.debug_cs);
  ReleaseCom(state.voxel_rasterizer);
  ReleaseCom(state.voxel_depth_state);
  ReleaseCom(state.voxel_blend_state);
  ReleaseCom(state.point_sampler);
  ReleaseCom(state.clipmap_cb);
  ReleaseCom(state.pass_cb);
  ReleaseCom(state.radiance_cb);
  ReleaseCom(state.identity_shadow_cb);
  ReleaseCom(state.lamp_srv);
  ReleaseCom(state.lamp_buffer);
  ReleaseCom(state.lamp_staging);
  ReleaseCom(state.octant_staging);
  state.lamp_staging_bytes = 0u;
  state.lamp_copied_bytes = 0u;

  for (auto& triple : state.pass_timings) {
    ReleaseCom(triple.disjoint);
    ReleaseCom(triple.begin);
    ReleaseCom(triple.end);
    triple.open = false;
    triple.pending = false;
  }
  for (auto& slot : state.voxelize_timings) {
    ReleaseCom(slot.disjoint);
    for (auto*& query : slot.begin) ReleaseCom(query);
    for (auto*& query : slot.end) ReleaseCom(query);
    slot.sample_count = 0u;
    slot.open = false;
    slot.pending = false;
  }
  state.voxelize_timing_active = kWrvVoxelizeTimingSlots;
  state.captured_epoch.clear();
  state.frame_keys.clear();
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
  state.timings = {};
  state.failed_tier = 0u;
  state.t53_bound = false;
  state.frame_reissues = 0u;
  state.frame_indirect_reissues = 0u;
  state.frame_oversized_reissues = 0u;
  state.frame_cache_hits = 0u;
  state.frame_shadow_dedup_hits = 0u;
  state.frame_uncaptured_seen = 0u;
  state.frame_reissue_triangles = 0u;
  state.recapture_wave_active = false;
  state.recapture_pending = false;
  state.recapture_burst = false;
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

  state.vram_bytes = Bytes3D(width, height, depth, 1u, 4u) * 2u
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

inline void ConfigureTier(uint32_t tier, WrvBackendState& state) {
  state.cascade_count = tier == static_cast<uint32_t>(WrvTier::Low) ? 3u : 4u;
  if (tier == static_cast<uint32_t>(WrvTier::High)) {
    state.grid[0] = 128u;
    state.grid[1] = 64u;
    state.grid[2] = 128u;
    const std::array<float, 4> voxel = {0.20f, 0.40f, 0.80f, 1.60f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = voxel[cascade];
    }
  } else if (tier == static_cast<uint32_t>(WrvTier::Mid)) {
    state.grid[0] = 64u;
    state.grid[1] = 32u;
    state.grid[2] = 64u;
    const std::array<float, 4> voxel = {0.25f, 0.50f, 1.00f, 2.00f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = voxel[cascade];
    }
  } else {
    state.grid[0] = 64u;
    state.grid[1] = 32u;
    state.grid[2] = 64u;
    const std::array<float, 3> voxel = {0.30f, 0.60f, 1.20f};
    for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
      state.voxel_size[cascade] = cascade < voxel.size() ? voxel[cascade] : voxel.back();
    }
  }
}

inline bool EnsureWorldResources(ID3D11Device* device, ID3D11DeviceContext* context, uint32_t tier) {
  WrvBackendState& state = g_backend;
  if (state.failed_tier == tier) return false;
  if (state.tier == tier && state.albedo_tex != nullptr) return true;
  ReleaseAll(state);
  if (tier == 0u) return false;
  state.tier = tier;
  state.backend_reason = WrvReasonCode::NONE;
  state.backend_status = "off";
  ConfigureTier(tier, state);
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

inline void UpdateClipmapOrigins(ID3D11DeviceContext* context, const float camera_pos[3]) {
  WrvBackendState& state = g_backend;
  // A jump of the same magnitude that wipes the lamp cache also invalidates every cached static draw at once.
  bool teleport = !state.clipmap_camera_valid;
  if (state.clipmap_camera_valid) {
    const float dx = camera_pos[0] - state.clipmap_camera[0];
    const float dy = camera_pos[1] - state.clipmap_camera[1];
    const float dz = camera_pos[2] - state.clipmap_camera[2];
    teleport = std::sqrt(dx * dx + dy * dy + dz * dz) >= kWrvLampWipeMeters;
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
    int32_t desired[3];
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      const int32_t center = static_cast<int32_t>(std::floor(camera_pos[axis] / voxel));
      desired[axis] = SnapToFour(center - static_cast<int32_t>(state.grid[axis]) / 2);
    }
    if (!state.origin_valid[cascade]) {
      for (uint32_t axis = 0u; axis < 3u; ++axis) state.origin[cascade][axis] = desired[axis];
      state.origin_valid[cascade] = true;
      continue;
    }
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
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

  // Every origin step re-queues the static set for a new epoch. M1 has no CPU-side per-draw world bounds, so it cannot
  // tell which casters touch the newly exposed band; the wave budgets in kSteady*/kBurst* drain the set over several
  // frames instead of clearing the cache outright and stalling one frame. A steady camera re-issues nothing.
  state.clipmap_epoch += 1u;
  if (teleport) {
    state.captured_epoch.clear();
    state.recapture_wave_active = true;
    state.recapture_burst = true;
    state.recapture_pending = false;
    // A teleport invalidates every cascade's mips and every sector's coverage at once.
    state.aniso_dirty_mask = (1u << state.cascade_count) - 1u;
    state.octant_last_epoch.fill(0u);
    state.octant_readback_epoch = 0u;
    state.octant_clipmap = 0u;
    state.octant_clipmap_reset = true;
  } else if (state.recapture_wave_active) {
    state.recapture_pending = true;
  } else {
    state.recapture_wave_active = true;
    state.recapture_burst = false;
    state.recapture_pending = false;
  }
  // Keys captured four epochs ago can never be a hit again, so the map is pruned only once it grows past the cap.
  if (state.captured_epoch.size() > kMaxCapturedEpochEntries) {
    std::erase_if(state.captured_epoch, [epoch = state.clipmap_epoch](const auto& entry) {
      return entry.second + 4u < epoch;
    });
  }
  if (!moved) return;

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
}

inline void UploadClipmapConstants(ID3D11DeviceContext* context) {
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
  cb.frame_index = static_cast<uint32_t>(state.frame_index);
  cb.lamp_count = state.lamp_upload_count;
  cb.voxel_octants_mask = state.octant_clipmap;
  const auto& render = internal::g_render;
  cb.camera_pos[0] = render.camera_pos[0];
  cb.camera_pos[1] = render.camera_pos[1];
  cb.camera_pos[2] = render.camera_pos[2];
  cb.camera_pos[3] = 0.70f;
  cb.internal_depth_w = state.screen_w;
  cb.internal_depth_h = state.screen_h;
  cb.sun_dir[0] = render.sun_dir[0];
  cb.sun_dir[1] = render.sun_dir[1];
  cb.sun_dir[2] = render.sun_dir[2];
  cb.sun_dir[3] = 0.f;
  cb.sun_color[0] = render.sun_color[0];
  cb.sun_color[1] = render.sun_color[1];
  cb.sun_color[2] = render.sun_color[2];
  cb.sun_color[3] = 0.f;
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(state.clipmap_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    std::memcpy(mapped.pData, &cb, sizeof(cb));
    context->Unmap(state.clipmap_cb, 0u);
  }
}

inline void UploadPassConstants(ID3D11DeviceContext* context, const WrvPassCb& pass) {
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(context->Map(g_backend.pass_cb, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
    std::memcpy(mapped.pData, &pass, sizeof(pass));
    context->Unmap(g_backend.pass_cb, 0u);
  }
}

inline void PassBegin(ID3D11DeviceContext* context, uint32_t pass) {
  internal::QueryTripleBegin(context, &g_backend.pass_timings[pass]);
}

inline void PassEnd(ID3D11DeviceContext* context, uint32_t pass) {
  internal::QueryTripleEnd(context, &g_backend.pass_timings[pass]);
}

// ---------------------------------------------------------------- static voxelizer capture

inline uint64_t ComputeStaticKey(ID3D11DeviceContext* context, const internal::DrawCall& call, uint32_t vs_hash,
                                 uint32_t source_tag) {
  ID3D11Buffer* vb = nullptr;
  UINT vb_stride = 0u;
  UINT vb_offset = 0u;
  context->IAGetVertexBuffers(0u, 1u, &vb, &vb_stride, &vb_offset);
  const uint64_t vb_ptr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(vb));
  if (vb != nullptr) vb->Release();

  uint64_t ib_ptr = 0u;
  UINT ib_offset = 0u;
  if (call.indexed) {
    ID3D11Buffer* ib = nullptr;
    DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
    context->IAGetIndexBuffer(&ib, &ib_format, &ib_offset);
    ib_ptr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ib));
    if (ib != nullptr) ib->Release();
  }

  uint64_t key = 0x517CC1B727220A95ull;
  key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(source_tag));
  key = falcom_extended_shadows::MixKey64(key, vs_hash);

  if (call.indirect) {
    // DrawInstancedIndirect / DrawIndexedInstancedIndirect: the args buffer and offset are the draw identity. The bound
    // DSV, its array slice and the shadow group are deliberately absent so the same caster deduplicates across slices.
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(call.arguments)));
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(call.arguments_offset));
    key = falcom_extended_shadows::MixKey64(key, static_cast<uint64_t>(call.indexed ? 1u : 0u));
    key = falcom_extended_shadows::MixKey64(key, vb_ptr);
    key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(vb_offset) << 32u) | vb_stride);
    key = falcom_extended_shadows::MixKey64(key, ib_ptr);
    key = falcom_extended_shadows::MixKey64(key, ib_offset);
    return key;
  }

  key = falcom_extended_shadows::MixKey64(key, vb_ptr);
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(vb_offset) << 32u) | vb_stride);
  key = falcom_extended_shadows::MixKey64(key, ib_ptr);
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(ib_offset) << 32u)
                                                | static_cast<uint32_t>(call.indexed ? 1u : 0u));
  key = falcom_extended_shadows::MixKey64(key, (static_cast<uint64_t>(call.first) << 32u) | call.count);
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

inline void IssueVoxelizerDraw(ID3D11DeviceContext* context, const internal::DrawCall& call, bool shadow,
                               int32_t shadow_cb_slot, ID3D11Buffer* scene_cb) {
  WrvBackendState& state = g_backend;

  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> saved_rtvs = {};
  ID3D11DepthStencilView* saved_dsv = nullptr;
  std::array<ID3D11UnorderedAccessView*, 8> saved_uavs = {};
  context->OMGetRenderTargetsAndUnorderedAccessViews(static_cast<UINT>(saved_rtvs.size()), saved_rtvs.data(), &saved_dsv,
                                                     0u, static_cast<UINT>(saved_uavs.size()), saved_uavs.data());
  UINT saved_rtv_slot_count = 0u;
  for (UINT index = 0u; index < saved_rtvs.size(); ++index) {
    if (saved_rtvs[index] != nullptr) saved_rtv_slot_count = index + 1u;
  }

  std::array<ID3D11Buffer*, 14> saved_gs_cb = {};
  std::array<UINT, 14> saved_gs_first = {};
  std::array<UINT, 14> saved_gs_count = {};
  ID3D11GeometryShader* saved_gs = nullptr;
  ID3D11PixelShader* saved_ps = nullptr;
  ID3D11Buffer* saved_ps_cb11 = nullptr;
  UINT saved_ps_cb11_first = 0u;
  UINT saved_ps_cb11_count = 0u;
  ID3D11DeviceContext1* context1 = nullptr;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->GSGetConstantBuffers1(0u, 14u, saved_gs_cb.data(), saved_gs_first.data(), saved_gs_count.data());
    context1->PSGetConstantBuffers1(11u, 1u, &saved_ps_cb11, &saved_ps_cb11_first, &saved_ps_cb11_count);
  } else {
    context->GSGetConstantBuffers(0u, 14u, saved_gs_cb.data());
    context->PSGetConstantBuffers(11u, 1u, &saved_ps_cb11);
  }
  context->GSGetShader(&saved_gs, nullptr, nullptr);
  context->PSGetShader(&saved_ps, nullptr, nullptr);
  ID3D11Buffer* saved_shadow_cb = nullptr;
  UINT saved_shadow_first = 0u;
  UINT saved_shadow_count = 0u;
  const int32_t shadow_slot = shadow ? shadow_cb_slot : -1;
  if (shadow && shadow_slot >= 0) {
    if (context1 != nullptr) {
      context1->VSGetConstantBuffers1(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb, &saved_shadow_first,
                                      &saved_shadow_count);
    } else {
      context->VSGetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb);
    }
  }
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> saved_viewports = {};
  UINT saved_viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  context->RSGetViewports(&saved_viewport_count, saved_viewports.data());
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> saved_scissors = {};
  UINT saved_scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
  context->RSGetScissorRects(&saved_scissor_count, saved_scissors.data());
  ID3D11RasterizerState* saved_rasterizer = nullptr;
  context->RSGetState(&saved_rasterizer);
  ID3D11DepthStencilState* saved_depth_state = nullptr;
  UINT saved_stencil_reference = 0u;
  context->OMGetDepthStencilState(&saved_depth_state, &saved_stencil_reference);
  ID3D11BlendState* saved_blend_state = nullptr;
  FLOAT saved_blend_factor[4] = {};
  UINT saved_sample_mask = 0u;
  context->OMGetBlendState(&saved_blend_state, saved_blend_factor, &saved_sample_mask);

  const D3D11_VIEWPORT voxel_viewport = {
      .TopLeftX = 0.f,
      .TopLeftY = 0.f,
      .Width = static_cast<float>(std::max(state.grid[0], state.grid[2])),
      .Height = static_cast<float>(std::max(state.grid[0], state.grid[2])),
      .MinDepth = 0.f,
      .MaxDepth = 1.f,
  };
  const D3D11_RECT voxel_scissor = {.left = 0,
                                    .top = 0,
                                    .right = static_cast<LONG>(std::max(state.grid[0], state.grid[2])),
                                    .bottom = static_cast<LONG>(std::max(state.grid[0], state.grid[2]))};
  context->GSSetShader(shadow ? state.voxelize_shadow_gs : state.voxelize_camera_gs, nullptr, 0u);
  context->PSSetShader(state.voxelize_ps, nullptr, 0u);
  ID3D11Buffer* clipmap_cb = state.clipmap_cb;
  context->GSSetConstantBuffers(11u, 1u, &clipmap_cb);
  context->PSSetConstantBuffers(11u, 1u, &clipmap_cb);
  if (!shadow && scene_cb != nullptr) {
    context->GSSetConstantBuffers(2u, 1u, &scene_cb);
  }
  if (shadow && shadow_slot >= 0) {
    context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &state.identity_shadow_cb);
  }
  context->OMSetRenderTargetsAndUnorderedAccessViews(
      1u, &state.dummy_rtv, nullptr, 1u, 3u,
      std::array<ID3D11UnorderedAccessView*, 3>{state.albedo_uav, state.normal_uav, state.octant_raw_uav}.data(), nullptr);
  context->RSSetViewports(1u, &voxel_viewport);
  context->RSSetScissorRects(1u, &voxel_scissor);
  context->RSSetState(state.voxel_rasterizer);
  context->OMSetDepthStencilState(state.voxel_depth_state, 0u);
  context->OMSetBlendState(state.voxel_blend_state, nullptr, 0xFFFFFFFFu);

  if (call.indirect) {
    if (call.indexed) {
      context->DrawIndexedInstancedIndirect(call.arguments, call.arguments_offset);
    } else {
      context->DrawInstancedIndirect(call.arguments, call.arguments_offset);
    }
  } else if (call.indexed) {
    context->DrawIndexedInstanced(call.count, call.instance_count, call.first, call.vertex_offset, call.first_instance);
  } else {
    context->DrawInstanced(call.count, call.instance_count, call.first, call.first_instance);
  }

  context->OMSetDepthStencilState(saved_depth_state, saved_stencil_reference);
  context->OMSetBlendState(saved_blend_state, saved_blend_factor, saved_sample_mask);
  context->RSSetState(saved_rasterizer);
  context->RSSetScissorRects(saved_scissor_count, saved_scissors.data());
  context->RSSetViewports(saved_viewport_count, saved_viewports.data());
  // D3D11 requires OM UAV slots to start at or above the RTV count, so the saved views are restored at that offset.
  const UINT saved_uav_slot = saved_rtv_slot_count;
  const UINT saved_uav_count = static_cast<UINT>(saved_uavs.size()) - saved_uav_slot;
  if (saved_uav_count == 0u) {
    context->OMSetRenderTargets(saved_rtv_slot_count, saved_rtvs.data(), saved_dsv);
  } else {
    context->OMSetRenderTargetsAndUnorderedAccessViews(saved_rtv_slot_count, saved_rtvs.data(), saved_dsv,
                                                       saved_uav_slot, saved_uav_count,
                                                       saved_uavs.data() + saved_uav_slot, nullptr);
  }
  context->PSSetShader(saved_ps, nullptr, 0u);
  context->GSSetShader(saved_gs, nullptr, 0u);
  if (context1 != nullptr) {
    context1->GSSetConstantBuffers1(0u, 14u, saved_gs_cb.data(), saved_gs_first.data(), saved_gs_count.data());
    if (saved_ps_cb11 == nullptr || (saved_ps_cb11_first == 0u && saved_ps_cb11_count == 4096u)) {
      context->PSSetConstantBuffers(11u, 1u, &saved_ps_cb11);
    } else {
      context1->PSSetConstantBuffers1(11u, 1u, &saved_ps_cb11, &saved_ps_cb11_first, &saved_ps_cb11_count);
    }
    if (shadow && shadow_slot >= 0) {
      if (saved_shadow_cb == nullptr || (saved_shadow_first == 0u && saved_shadow_count == 4096u)) {
        context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb);
      } else {
        context1->VSSetConstantBuffers1(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb, &saved_shadow_first,
                                        &saved_shadow_count);
      }
    }
    context1->Release();
  } else {
    context->GSSetConstantBuffers(0u, 14u, saved_gs_cb.data());
    context->PSSetConstantBuffers(11u, 1u, &saved_ps_cb11);
    if (shadow && shadow_slot >= 0) {
      context->VSSetConstantBuffers(static_cast<UINT>(shadow_slot), 1u, &saved_shadow_cb);
    }
  }
  if (saved_shadow_cb != nullptr) saved_shadow_cb->Release();
  if (saved_ps_cb11 != nullptr) saved_ps_cb11->Release();
  for (auto* buffer : saved_gs_cb) {
    if (buffer != nullptr) buffer->Release();
  }
  if (saved_ps != nullptr) saved_ps->Release();
  if (saved_gs != nullptr) saved_gs->Release();
  if (saved_rasterizer != nullptr) saved_rasterizer->Release();
  if (saved_depth_state != nullptr) saved_depth_state->Release();
  if (saved_blend_state != nullptr) saved_blend_state->Release();
  for (auto* uav : saved_uavs) {
    if (uav != nullptr) uav->Release();
  }
  for (auto* rtv : saved_rtvs) {
    if (rtv != nullptr) rtv->Release();
  }
  if (saved_dsv != nullptr) saved_dsv->Release();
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
  if (render.camera_valid) {
    if (!state.lamp_camera_valid) {
      std::copy(std::begin(render.camera_pos), std::end(render.camera_pos), std::begin(state.lamp_camera));
      state.lamp_camera_valid = true;
    } else {
      const float dx = render.camera_pos[0] - state.lamp_camera[0];
      const float dy = render.camera_pos[1] - state.lamp_camera[1];
      const float dz = render.camera_pos[2] - state.lamp_camera[2];
      const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
      if (distance > kWrvLampWipeMeters) {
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
  if (!state.lamp_map_pending || state.lamp_staging == nullptr) return;
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT result = context->Map(state.lamp_staging, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == DXGI_ERROR_WAS_STILL_DRAWING) return;
  if (result != S_OK) {
    state.lamp_map_pending = false;
    state.lamp_copy_pending = false;
    return;
  }
  const uint64_t now = GetTickCount64();
  const auto* records = static_cast<const falcom_world::game_lights::LightParamCpu*>(mapped.pData);
  const uint64_t record_count = state.lamp_copied_bytes / sizeof(falcom_world::game_lights::LightParamCpu);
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
    uint64_t last_seen = now;
    for (auto iterator = state.lamp_map.begin(); iterator != state.lamp_map.end();) {
      const WrvCachedLamp& existing = iterator->second.lamp;
      const float dx = existing.pos_radius[0] - record.pos[0];
      const float dy = existing.pos_radius[1] - record.pos[1];
      const float dz = existing.pos_radius[2] - record.pos[2];
      const bool merge = iterator->first != key && ((existing.params[3] > 0.5f) == is_spot)
          && iterator->second.last_seen_ms != now
          && dx * dx + dy * dy + dz * dz <= kWrvLampMergeMeters * kWrvLampMergeMeters;
      if (merge) {
        last_seen = std::max(last_seen, iterator->second.last_seen_ms);
        iterator = state.lamp_map.erase(iterator);
      } else {
        ++iterator;
      }
    }
    entry.last_seen_ms = last_seen;
    state.lamp_map.insert_or_assign(key, entry);
  }
  state.lamp_last_poll_ms = now;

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
  // voxel_size[last]: 57.6 m Low, 96 m Mid, 153.6 m High. A fixed 96 m would evict every High-tier lamp between 96 and
  // 154 m that still lights the far cascade. A lamp sampled by this very poll is never evicted, so the reach test can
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
  context->Unmap(state.lamp_staging, 0u);
  state.lamp_map_pending = false;
  state.lamp_copy_pending = false;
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
  ID3D11Buffer* scene_cb = nullptr;
};

inline void RunVoxelPasses(ID3D11DeviceContext* context, const WrvLightingInputs& inputs, uint32_t profile) {
  WrvBackendState& state = g_backend;

  // Radiance.
  {
    PassBegin(context, kPassRadiance);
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
    const float constants[4] = {2.f, 0.70f, 32.f, static_cast<float>(profile)};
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
    PassEnd(context, kPassRadiance);
  }

  // Relight runs before inject: it reads the tier words and writes the six face mips, so injecting first would let the
  // relight overwrite fresh Tier-3 voxels whenever their slice came around. Each face texel carries un-premultiplied
  // radiance plus the surface's directional coverage, so six UAVs are enough and the opacity volume is gone.
  {
    PassBegin(context, kPassRelight);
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
    context->CSSetShader(state.relight_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 6u, uavs.data(), nullptr);
    for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
      const uint32_t divisor = (state.tier == static_cast<uint32_t>(WrvTier::Low) || cascade != 0u) ? 4u : 2u;
      const uint32_t slices = std::max(1u, CeilDiv(state.grid[2], divisor));
      const uint32_t start = state.relight_cursor[cascade] < state.grid[2] ? state.relight_cursor[cascade] : 0u;
      const uint32_t count = std::min(slices, state.grid[2] - start);
      WrvPassCb pass = {};
      pass.state[0] = cascade;
      pass.state[1] = start;
      pass.state[2] = count;
      UploadPassConstants(context, pass);
      context->Dispatch(CeilDiv(state.grid[0], 8u), CeilDiv(state.grid[1], 8u), count);
      state.relight_cursor[cascade] = (start + count) % state.grid[2];
    }
    context->CSSetUnorderedAccessViews(0u, 6u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 4u, kNullSrvs);
    context->CSSetShaderResources(10u, 6u, kNullSrvs);
    PassEnd(context, kPassRelight);
  }

  // Inject: 8 UAVs, u0/u1 tier+normal, u2..u7 faces. The shader runs on the radiance grid (half the internal depth), so
  // the dispatch is sized from radiance_w/h and c3 of WrvPass tells it which executable's material flags to test.
  {
    PassBegin(context, kPassInject);
    std::array<ID3D11ShaderResourceView*, 4> srvs = {inputs.depth, inputs.mrt0, inputs.color, state.radiance_srv};
    std::array<ID3D11UnorderedAccessView*, 8> uavs = {
        state.albedo_uav, state.normal_uav, state.face_mip_uav[0][0], state.face_mip_uav[1][0],
        state.face_mip_uav[2][0], state.face_mip_uav[3][0], state.face_mip_uav[4][0], state.face_mip_uav[5][0]};
    WrvPassCb pass = {};
    pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
    pass.flags[2] = profile;
    UploadPassConstants(context, pass);
    context->CSSetShaderResources(0u, 4u, srvs.data());
    BindComputeConstants(context, inputs.scene_cb);
    context->CSSetShader(state.inject_cs, nullptr, 0u);
    context->CSSetUnorderedAccessViews(0u, 8u, uavs.data(), nullptr);
    context->Dispatch(CeilDiv(state.radiance_w, 8u), CeilDiv(state.radiance_h, 8u), 1u);
    context->CSSetUnorderedAccessViews(0u, 8u, kNullUavs, nullptr);
    context->CSSetShaderResources(0u, 4u, kNullSrvs);
    PassEnd(context, kPassInject);
  }

  // Aniso mips: one dispatch per face builds that face's mips 1 and 2 and writes mip 2 straight into the bounce texture.
  // Cascade 0 plus one rotating far cascade are always refreshed; a cascade whose origin stepped this frame is added
  // through aniso_dirty_mask. The active set is packed into clear_min and state.z so the shader maps its dispatch slot
  // back to a real cascade without dynamic indexing. A dispatch reads only its own face's mip 0 (one SRV), so the
  // working set is one face instead of six, and mip 2 no longer needs a CopySubresourceRegion.
  {
    PassBegin(context, kPassMips);
    context->CSSetShader(state.aniso_cs, nullptr, 0u);
    const uint32_t all_mask = (1u << state.cascade_count) - 1u;
    uint32_t active_mask = (state.aniso_dirty_mask | 1u) & all_mask;
    if (state.cascade_count > 1u) {
      const uint32_t far_cascade =
          1u + ((state.aniso_far_cursor - 1u) % (state.cascade_count - 1u));
      active_mask |= 1u << far_cascade;
      state.aniso_far_cursor = (state.aniso_far_cursor % (state.cascade_count - 1u)) + 1u;
    }
    uint32_t active[kMaxWrvCascades] = {};
    uint32_t active_count = 0u;
    for (uint32_t cascade = 0u; cascade < state.cascade_count; ++cascade) {
      if ((active_mask & (1u << cascade)) == 0u) continue;
      active[active_count] = cascade;
      active_count += 1u;
    }
    state.aniso_dirty_mask = 0u;
    const uint32_t mip1_width = std::max(1u, state.grid[0] >> 1u);
    const uint32_t mip1_height = std::max(1u, state.grid[1] >> 1u);
    const uint32_t mip1_depth = std::max(1u, state.grid[2] >> 1u);
    BindComputeConstants(context, nullptr);
    for (uint32_t face = 0u; face < kWrvFaceCount; ++face) {
      WrvPassCb pass = {};
      pass.state[2] = active_count;
      pass.state[3] = face;
      for (uint32_t index = 0u; index < active_count; ++index) {
        pass.clear_min[index] = static_cast<int32_t>(active[index]);
      }
      UploadPassConstants(context, pass);
      context->CSSetShaderResources(0u, 1u, &state.face_mip0_srv[face]);
      std::array<ID3D11UnorderedAccessView*, 3> uavs = {
          state.face_mip_uav[face][1], state.face_mip_uav[face][2], state.bounce_uav[face]};
      context->CSSetUnorderedAccessViews(0u, 3u, uavs.data(), nullptr);
      context->Dispatch(CeilDiv(mip1_width, 4u), CeilDiv(mip1_height, 4u), CeilDiv(mip1_depth * active_count, 4u));
      context->CSSetUnorderedAccessViews(0u, 3u, kNullUavs, nullptr);
      context->CSSetShaderResources(0u, 1u, kNullSrvs);
    }
    PassEnd(context, kPassMips);
  }
}

inline void RunDebugPass(ID3D11DeviceContext* context, const WrvLightingInputs& inputs, uint32_t view) {
  WrvBackendState& state = g_backend;
  if (view == 0u || state.debug_uav == nullptr) return;
  std::array<ID3D11ShaderResourceView*, 6> first = {state.albedo_srv, state.normal_srv, nullptr,
                                                    inputs.depth, state.radiance_srv, state.octant_srv};
  std::array<ID3D11ShaderResourceView*, 6> faces = {state.face_srv[0], state.face_srv[1], state.face_srv[2],
                                                    state.face_srv[3], state.face_srv[4], state.face_srv[5]};
  WrvPassCb pass = {};
  pass.flags[0] = view;
  pass.flags[1] = internal::g_render.depth_inverted ? 1u : 0u;
  UploadPassConstants(context, pass);
  context->CSSetShaderResources(0u, 6u, first.data());
  context->CSSetShaderResources(10u, 6u, faces.data());
  BindComputeConstants(context, inputs.scene_cb);
  context->CSSetShader(state.debug_cs, nullptr, 0u);
  context->CSSetUnorderedAccessViews(0u, 1u, &state.debug_uav, nullptr);
  context->Dispatch(CeilDiv(state.screen_w, 8u), CeilDiv(state.screen_h, 8u), 1u);
  context->CSSetUnorderedAccessViews(0u, 1u, kNullUavs, nullptr);
  context->CSSetShaderResources(0u, 6u, kNullSrvs);
  context->CSSetShaderResources(10u, 6u, kNullSrvs);
}

inline float* TimingField(WrvPassTimings& timings, uint32_t pass) {
  switch (pass) {
    case kPassRadiance: return &timings.radiance_ms;
    case kPassInject: return &timings.inject_ms;
    case kPassRelight: return &timings.relight_ms;
    case kPassMips: return &timings.mips_ms;
    default: return &timings.total_ms;
  }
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

// Releasing a debug texture while its SRV is still bound to t53 keeps the resource alive; always unbind first.
inline void UnbindDebug(ID3D11DeviceContext* context) {
  if (context == nullptr || !g_backend.t53_bound) return;
  ID3D11ShaderResourceView* null_view = nullptr;
  context->PSSetShaderResources(53u, 1u, &null_view);
  g_backend.t53_bound = false;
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

inline void CaptureStaticDraw(ID3D11DeviceContext* context, const internal::DrawCall& call,
                              const internal::VertexShaderInfo& vertex, bool shadow) {
  WrvBackendState& state = g_backend;
  // Only rigid casters are voxelized: skinned, wind and animated geometry is re-issued from a stale pose and bakes a
  // permanent trail, so it must never enter the static cache.
  if (vertex.vs_class != falcom_world::contract::VsClass::Rigid) return;
  if (shadow && (!vertex.shadow_world_compatible || vertex.shadow_cb_slot < 0)) return;
  if (!(call.indirect == false || call.indirect_draw_count == 1u)) return;

  const uint32_t source_tag = shadow ? 0u : 1u;
  const uint64_t key = ComputeStaticKey(context, call, vertex.hash, source_tag);
  const bool first_this_frame = state.frame_keys.insert(key).second;
  if (!first_this_frame) {
    if (shadow) {
      state.frame_shadow_dedup_hits += 1u;
      state.total_shadow_dedup += 1u;
    }
    return;
  }
  const auto captured = state.captured_epoch.find(key);
  if (captured != state.captured_epoch.end() && captured->second == state.clipmap_epoch) {
    state.frame_cache_hits += 1u;
    state.total_cache_hits += 1u;
    return;
  }

  // Only a direct draw has a CPU-side primitive count; an indirect draw is charged to its own draw cap instead.
  uint64_t triangles = 0u;
  if (!call.indirect) {
    const D3D11_PRIMITIVE_TOPOLOGY topology = [context]() {
      D3D11_PRIMITIVE_TOPOLOGY value = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
      context->IAGetPrimitiveTopology(&value);
      return value;
    }();
    const uint64_t primitives = topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
        ? static_cast<uint64_t>(call.count) / 3u
        : (call.count >= 3u ? static_cast<uint64_t>(call.count) - 2u : 0u);
    triangles = primitives * call.instance_count;
  }
  const bool burst = state.recapture_wave_active && state.recapture_burst;
  const uint32_t draw_cap = burst ? kBurstReissuesPerFrame : kSteadyReissuesPerFrame;
  const uint32_t indirect_cap = burst ? kBurstIndirectReissuesPerFrame : kSteadyIndirectReissuesPerFrame;
  const uint64_t triangle_cap = burst ? kBurstReissueTrianglesPerFrame : kSteadyReissueTrianglesPerFrame;
  if (state.frame_reissues >= draw_cap) {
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
  if (!AdmitVoxelizerDraw(context)) return;

  ID3D11Buffer* scene_cb = nullptr;
  if (!shadow && vertex.scene_cb_slot >= 0) {
    context->VSGetConstantBuffers(static_cast<UINT>(vertex.scene_cb_slot), 1u, &scene_cb);
    if (scene_cb == nullptr) return;
  }

  // Voxelizer GPU timing: the first admitted reissue of a frame takes a free in-flight slot and starts its disjoint;
  // every reissue then adds a begin/end timestamp pair, so the report reads a real per-frame pass total instead of one
  // draw's sample.
  if (state.voxelize_timing_active >= kWrvVoxelizeTimingSlots) {
    ID3D11Device* device = nullptr;
    context->GetDevice(&device);
    const D3D11_QUERY_DESC disjoint_desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
    for (uint32_t index = 0u; device != nullptr && index < kWrvVoxelizeTimingSlots; ++index) {
      WrvBackendState::VoxelizeTimingSlot& slot = state.voxelize_timings[index];
      if (slot.open || slot.pending) continue;
      if (slot.disjoint == nullptr && FAILED(device->CreateQuery(&disjoint_desc, &slot.disjoint))) {
        slot.disjoint = nullptr;
        continue;
      }
      slot.sample_count = 0u;
      context->Begin(slot.disjoint);
      slot.open = true;
      state.voxelize_timing_active = index;
      break;
    }
    if (device != nullptr) device->Release();
  }
  ID3D11Query* timestamp_begin = nullptr;
  ID3D11Query* timestamp_end = nullptr;
  WrvBackendState::VoxelizeTimingSlot* timing_slot = nullptr;
  if (state.voxelize_timing_active < kWrvVoxelizeTimingSlots) {
    timing_slot = &state.voxelize_timings[state.voxelize_timing_active];
    if (timing_slot->sample_count < kWrvVoxelizeTimingMaxSamples) {
      ID3D11Device* device = nullptr;
      context->GetDevice(&device);
      if (device != nullptr) {
        const D3D11_QUERY_DESC timestamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
        if (timing_slot->begin[timing_slot->sample_count] == nullptr) {
          device->CreateQuery(&timestamp_desc, &timing_slot->begin[timing_slot->sample_count]);
        }
        if (timing_slot->end[timing_slot->sample_count] == nullptr) {
          device->CreateQuery(&timestamp_desc, &timing_slot->end[timing_slot->sample_count]);
        }
        device->Release();
      }
      timestamp_begin = timing_slot->begin[timing_slot->sample_count];
      timestamp_end = timing_slot->end[timing_slot->sample_count];
    }
  }
  if (timestamp_begin != nullptr) context->End(timestamp_begin);
  IssueVoxelizerDraw(context, call, shadow, vertex.shadow_cb_slot, scene_cb);
  if (timestamp_end != nullptr) context->End(timestamp_end);
  if (timestamp_begin != nullptr && timestamp_end != nullptr) timing_slot->sample_count += 1u;
  if (scene_cb != nullptr) scene_cb->Release();

  state.captured_epoch.insert_or_assign(key, state.clipmap_epoch);
  state.frame_reissues += 1u;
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

inline void RunLightingPasses(ID3D11DeviceContext* context, uint32_t ps_hash) {
  WrvBackendState& state = g_backend;
  if (!IsSupportedLightingHash(g_game_profile, ps_hash) || state.radiance_tex == nullptr
      || state.albedo_tex == nullptr) {
    if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
    UnbindDebug(context);
    return;
  }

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
                                           views.shadow, views.lamps, views.lamp_tiles, views.csm}) {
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
    if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
    UnbindDebug(context);
    release_inputs(inputs);
    return;
  }
  state.backend_reason = WrvReasonCode::NONE;
  // A failed debug-target allocation must keep naming its stage; otherwise this frame overwrites the status with "ok"
  // and a black debug view reports healthy. EnsureDebugTarget clears the flag once the view returns to Off.
  if (!state.debug_target_failed) state.backend_status = "ok";

  SampleLampBuffer(context);
  UploadLampTable(context);
  UploadClipmapConstants(context);

  SavedComputeState saved_compute;
  saved_compute.Save(context);
  RunVoxelPasses(context, inputs, static_cast<uint32_t>(g_game_profile) - 1u);
  const uint32_t debug_view = RequestedDebugView();
  RunDebugPass(context, inputs, debug_view);
  // Restoring the game's compute bindings also unbinds debug_uav, which the debug texture is about to be bound as t53.
  saved_compute.Restore(context);

  ID3D11ShaderResourceView* null_view = nullptr;
  if (debug_view != 0u && state.debug_srv != nullptr) {
    context->PSSetShaderResources(53u, 1u, &state.debug_srv);
    state.t53_bound = true;
  } else {
    context->PSSetShaderResources(53u, 1u, &null_view);
    state.t53_bound = false;
  }
  if (g_flag_enabled != nullptr) *g_flag_enabled = 1.f;
  if (g_flag_debug_view != nullptr) *g_flag_debug_view = static_cast<float>(debug_view);
  if (g_flag_debug_bound != nullptr) {
    *g_flag_debug_bound = (debug_view != 0u && state.debug_srv != nullptr) ? 1.f : 0.f;
  }

  release_inputs(inputs);
}

inline void ObserveWrvDraw(reshade::api::command_list* cmd_list, const internal::DrawCall& call) {
  const uint32_t tier = DesiredTier();
  WrvBackendState& state = g_backend;
  if (tier == 0u) {
    if (state.tier != 0u || state.t53_bound) {
      if (state.t53_bound) {
        if (ID3D11DeviceContext* context = GetImmediateContext(cmd_list); context != nullptr) {
          ID3D11ShaderResourceView* null_view = nullptr;
          context->PSSetShaderResources(53u, 1u, &null_view);
        }
      }
      if (state.tier != 0u) ReleaseAll(state);
      state.t53_bound = false;
    }
    state.failed_tier = 0u;
    // Returning to Off clears every failure; an unsupported game's reason is re-latched by DesiredTier each draw.
    if (EffectiveTier() == 0u) {
      state.backend_reason = WrvReasonCode::NONE;
      state.backend_status = "off";
    }
    if (g_flag_enabled != nullptr) *g_flag_enabled = 0.f;
    if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
    return;
  }
  ID3D11DeviceContext* context = GetImmediateContext(cmd_list);
  if (context == nullptr) return;

  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (device == nullptr) return;
  if (state.tier != 0u && state.tier != tier) UnbindDebug(context);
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
    state.frame_keys.clear();
    state.frame_reissues = 0u;
    state.frame_indirect_reissues = 0u;
    state.frame_oversized_reissues = 0u;
    state.frame_cache_hits = 0u;
    state.frame_shadow_dedup_hits = 0u;
    state.frame_reissue_triangles = 0u;
    // A wave is done once a whole frame admitted no uncaptured draw; a wave requested while it ran starts next.
    if (state.recapture_wave_active && state.frame_uncaptured_seen == 0u) {
      state.recapture_wave_active = false;
    }
    if (!state.recapture_wave_active && state.recapture_pending) {
      state.recapture_wave_active = true;
      state.recapture_pending = false;
    }
    state.frame_uncaptured_seen = 0u;
    ClearFrameOctantMask(context);
    UpdateClipmapOrigins(context, render.camera_pos);
    UploadClipmapConstants(context);
  }
  if (render.depth_w != 0u && render.depth_h != 0u
      && (state.screen_w != render.depth_w || state.screen_h != render.depth_h || state.radiance_tex == nullptr)) {
    UnbindDebug(context);
    CreateScreenResources(device, context, render.depth_w, render.depth_h);
    UploadClipmapConstants(context);
  }
  // The debug target follows the requested view rather than the tier: Off releases it, a view allocates it once.
  EnsureDebugTarget(device, context, RequestedDebugView() != 0u);
  device->Release();

  uint32_t ps_hash = renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader);
  if (IsSupportedLightingHash(g_game_profile, ps_hash)) {
    RunLightingPasses(context, ps_hash);
    return;
  }

  uint64_t vertex_pipeline = 0u;
  uint64_t pixel_pipeline = 0u;
  if (auto* shader_state = renodx::utils::shader::GetCurrentState(cmd_list); shader_state != nullptr) {
    vertex_pipeline = shader_state->stage_states[renodx::utils::shader::VERTEX_INDEX].pipeline.handle;
    pixel_pipeline = shader_state->stage_states[renodx::utils::shader::PIXEL_INDEX].pipeline.handle;
  }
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

  std::array<ID3D11RenderTargetView*, 8> rtvs = {};
  ID3D11DepthStencilView* dsv = nullptr;
  context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
  uint32_t rtv_count = 0u;
  for (auto* rtv : rtvs) {
    if (rtv != nullptr) rtv_count += 1u;
  }

  // Shadow casters must be rigid and non-character: a skinned draw re-issued from a stale pose bakes a permanent grey
  // trail where the character used to stand, and an alpha-tested caster would need its mask to be voxelized correctly.
  const bool shadow = dsv != nullptr && vertex.view == falcom_world::contract::VsView::Light
      && vertex.vs_class == falcom_world::contract::VsClass::Rigid
      && (pixel_pipeline == 0u || (pixel_known && !pixel.alpha_tested && !pixel.non_static_caster));
  const bool gbuffer = dsv != nullptr && vertex.view == falcom_world::contract::VsView::Camera && rtv_count >= 2u
      && vertex.vs_class == falcom_world::contract::VsClass::Rigid && pixel_known && !pixel.alpha_tested
      && !pixel.non_static_caster;
  if ((shadow || gbuffer) && (!call.indirect || call.indirect_draw_count == 1u)) {
    CaptureStaticDraw(context, call, vertex, shadow);
  }

  for (auto* rtv : rtvs) {
    if (rtv != nullptr) rtv->Release();
  }
  if (dsv != nullptr) dsv->Release();
}

inline void PollOctantReadback(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  if (state.octant_staging == nullptr) return;
  if (!state.octant_map_pending) {
    const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u, .right = 8u, .bottom = 1u, .back = 1u};
    context->CopySubresourceRegion(state.octant_staging, 0u, 0u, 0u, 0u, state.octant_buffer, 0u, &box);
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

inline void PollPassTimings(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  for (uint32_t pass = 0u; pass < kPassCount; ++pass) {
    // kPassVoxelize is measured by the per-draw pool below, not by a pass triple.
    if (pass == kPassVoxelize) continue;
    const double measured = internal::QueryTriplePoll(context, &state.pass_timings[pass]);
    if (measured < 0.0) continue;
    float& field = *TimingField(state.timings, pass);
    field = field <= 0.f ? static_cast<float>(measured) : field * 0.9f + static_cast<float>(measured) * 0.1f;
  }
}

// Sums one frame slot's begin/end pairs into the voxelizer EMA. Slots are polled without flushing, so a result that is
// still on the GPU simply waits for a later present.
inline void PollVoxelizeTimings(ID3D11DeviceContext* context) {
  WrvBackendState& state = g_backend;
  for (WrvBackendState::VoxelizeTimingSlot& slot : state.voxelize_timings) {
    if (!slot.pending) continue;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
    const HRESULT disjoint_result = context->GetData(slot.disjoint, &disjoint, sizeof(disjoint),
                                                     D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (disjoint_result == S_FALSE) continue;
    slot.pending = false;
    if (disjoint_result != S_OK || disjoint.Disjoint || disjoint.Frequency == 0u) {
      slot.sample_count = 0u;
      continue;
    }
    UINT64 total_ticks = 0u;
    uint32_t samples = 0u;
    for (uint32_t index = 0u; index < slot.sample_count; ++index) {
      UINT64 begin = 0u;
      UINT64 end = 0u;
      if (context->GetData(slot.begin[index], &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
          || context->GetData(slot.end[index], &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
          || end <= begin) {
        continue;
      }
      total_ticks += end - begin;
      samples += 1u;
    }
    slot.sample_count = 0u;
    if (samples == 0u) continue;
    const double milliseconds = static_cast<double>(total_ticks) * 1000.0 / static_cast<double>(disjoint.Frequency);
    state.timings.voxelize_ms = state.timings.voxelize_ms <= 0.f
        ? static_cast<float>(milliseconds)
        : state.timings.voxelize_ms * 0.9f + static_cast<float>(milliseconds) * 0.1f;
  }
}

inline void PublishRuntimeStats() {
  WrvBackendState& state = g_backend;
  // Read the capture status before taking the stats lock: the capture worker takes its own publication lock and must
  // never be nested under the stats lock.
  const capture::CaptureStatus capture_status = capture::GetStatus();
  const std::unique_lock lock(g_runtime_stats.mutex);
  g_runtime_stats.tier =
      state.backend_reason == WrvReasonCode::BACKEND_INIT_FAILED ? 0u : state.tier;
  g_runtime_stats.debug_view = RequestedDebugView();
  g_runtime_stats.internal_depth_w = state.screen_w;
  g_runtime_stats.internal_depth_h = state.screen_h;
  g_runtime_stats.wrv_vram_bytes = state.vram_bytes;
  g_runtime_stats.voxel_octants_frame = state.octant_frame;
  g_runtime_stats.voxel_octants_clipmap = state.octant_clipmap;
  g_runtime_stats.static_reissue_direct = state.total_reissue_direct;
  g_runtime_stats.static_reissue_indirect = state.total_reissue_indirect;
  g_runtime_stats.static_cache_hits = state.total_cache_hits;
  g_runtime_stats.static_shadow_dedup_hits = state.total_shadow_dedup;
  g_runtime_stats.lamp_cache_active = state.lamp_upload_count;
  g_runtime_stats.lamp_cache_map = static_cast<uint32_t>(state.lamp_map.size());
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
  g_runtime_stats.backend_reason = state.backend_reason;
  g_runtime_stats.backend_status = state.backend_status;
  g_runtime_stats.capture = WrvCaptureSummary{
      .phase = capture::PhaseName(capture_status.phase),
      .view_index = capture_status.view_index,
      .enqueued = capture_status.enqueued_count,
      .saved = capture_status.saved_count,
      .failed = capture_status.failed_count,
      .error = capture_status.error,
  };
  // total_ms belongs to WRV: it is the sum of the WRV passes. The M0 frame total (g_render.total_ms) is a different
  // measurement and is published separately as frame_gpu_ms.
  WrvPassTimings timings = state.timings;
  timings.total_ms = timings.voxelize_ms + timings.radiance_ms + timings.inject_ms + timings.relight_ms + timings.mips_ms;
  g_runtime_stats.timings = timings;
}

// ---------------------------------------------------------------- public callbacks

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  internal::DrawCall call = {.count = vertex_count, .instance_count = instance_count, .first = first_vertex,
                             .first_instance = first_instance};
  ObserveWrvDraw(cmd_list, call);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  internal::DrawCall call = {.indexed = true, .count = index_count, .instance_count = instance_count,
                             .first = first_index, .vertex_offset = static_cast<uint32_t>(vertex_offset),
                             .first_instance = first_instance};
  ObserveWrvDraw(cmd_list, call);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t draw_count,
                                     uint32_t stride) {
  (void)stride;
  if (type == reshade::api::indirect_command::draw || type == reshade::api::indirect_command::draw_indexed) {
    internal::DrawCall call = {
        .indexed = type == reshade::api::indirect_command::draw_indexed,
        .indirect = true,
        .arguments = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle)),  // NOLINT(performance-no-int-to-ptr)
        .arguments_offset = static_cast<uint32_t>(offset),
        .indirect_draw_count = draw_count,
    };
    ObserveWrvDraw(cmd_list, call);
  }
  return false;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                      const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  // The debug-view capture runs before the tier gate: a cold capture starts from Off and needs the swapchain readback
  // even while WRV has released every resource. It also runs before ReShade draws its overlay, so the PNGs stay clean.
  capture::OnPresent(queue, swapchain, g_backend.recapture_wave_active || g_backend.recapture_pending,
                     internal::g_render.frame);
  if (DesiredTier() == 0u) {
    WrvBackendState& state = g_backend;
    if (state.t53_bound && queue != nullptr) {
      if (auto* immediate = queue->get_immediate_command_list(); immediate != nullptr) {
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
        if (context != nullptr) {
          ID3D11ShaderResourceView* null_view = nullptr;
          context->PSSetShaderResources(53u, 1u, &null_view);
        }
      }
      state.t53_bound = false;
    }
    if (state.tier != 0u) ReleaseAll(state);
    state.failed_tier = 0u;
    if (g_flag_enabled != nullptr) *g_flag_enabled = 0.f;
    if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
    PublishRuntimeStats();
    return;
  }
  WrvBackendState& state = g_backend;
  auto* immediate = queue != nullptr ? queue->get_immediate_command_list() : nullptr;
  auto* context = immediate != nullptr
      ? reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()))  // NOLINT(performance-no-int-to-ptr)
      : nullptr;
  if (context != nullptr && state.tier != 0u) {
    if (state.voxelize_timing_active < kWrvVoxelizeTimingSlots) {
      WrvBackendState::VoxelizeTimingSlot& slot = state.voxelize_timings[state.voxelize_timing_active];
      context->End(slot.disjoint);
      slot.open = false;
      slot.pending = true;
      state.voxelize_timing_active = kWrvVoxelizeTimingSlots;
    } else if (state.frame_reissues == 0u) {
      // Standing still re-issues nothing, so the last measured voxelizer time decays to a true zero.
      state.timings.voxelize_ms *= 0.9f;
      if (state.timings.voxelize_ms < 0.0005f) state.timings.voxelize_ms = 0.f;
    }
    PollLampReadback(context);
    PollOctantReadback(context);
    PollPassTimings(context);
    PollVoxelizeTimings(context);
  }
  // A requested tier whose resources never came up (unsupported game or a failed creation) still publishes, with
  // tier 0 plus the latched backend_reason/backend_status, instead of silently looking like Off.
  PublishRuntimeStats();
}

inline void OnDestroyDevice(reshade::api::device* device) {
  (void)device;
  capture::OnDestroyDevice();
  ReleaseAll(g_backend);
  if (g_flag_enabled != nullptr) *g_flag_enabled = 0.f;
  if (g_flag_debug_bound != nullptr) *g_flag_debug_bound = 0.f;
}

}  // namespace backend
}  // namespace falcom_wrv
