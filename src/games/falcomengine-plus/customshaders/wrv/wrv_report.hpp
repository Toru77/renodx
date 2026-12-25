#pragma once

// WRV M0 diagnostics: a passive draw/resource/lamp/SSGI/forward-t17 observer, a
// native D3D11 timestamp ring, the in-memory log ring, and the one-click
// clipboard report.
//
// Off fast path: every public entry point is one atomic load and a return.
// Lock rule (AGENTS.md): this file never holds a mutex across a D3D11, ReShade
// or Win32 call. D3D11 state is read into stack locals, then the published
// snapshot is updated under its own lock.
// Non-blocking rule: GetData always uses D3D11_ASYNC_GETDATA_DONOTFLUSH and Map
// always uses D3D11_MAP_FLAG_DO_NOT_WAIT.
//
// Classification: OnInitPipeline parses each vertex shader's DXBC once (its
// contract::VsView and cb_shadow slot) and each pixel shader once (its
// contract::ForwardEnv verdict and G-buffer flag literal), so ObserveDraw only
// looks up the bound pipelines. Shadow draws are camera-independent light-view
// draws or draws with no render target, G-buffer draws are camera-view draws
// with two or more render targets.
//
// The Kai t9 SSGI producer is timed by a 4-slot timestamp ring closed by the
// next observed command, and the closing command type and its pixel shader hash
// are published so the measured gap stays auditable.

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../../utils/hash.hpp"
#include "../../../../utils/pipeline.hpp"
#include "../../../../utils/shader.hpp"
#include "../../../../utils/state.hpp"
#include "../../extended_shadows_diag.hpp"
#include "../../frame_queue.hpp"
#include "../../world/contract/dxbc_patch.hpp"
#include "../../world/contract/shader_contract.hpp"
#include "../../world/game_lights.hpp"
#include "./wrv_profiler.hpp"
#include "./wrv_types.hpp"

namespace falcom_wrv {

inline constexpr std::array<uint32_t, 4> LIGHTING_HASHES = {0x430ED091u, 0xF6C55E5Fu, 0xFDAAF80Eu, 0xCA3D8596u};
inline constexpr std::array<uint32_t, 4> WATER_SSR_HASHES = {0x209125C1u, 0xA1668427u, 0x8B35370Au, 0x17F931DEu};
// The lighting pixel shader's depth SRV is game-specific (t4 on Sora, t3 on Kai). addon.cpp owns that mapping and
// supplies the resolved register here; max() means it was never supplied, so the census leaves depth at 0 rather
// than guessing a register.
inline std::atomic<uint32_t> g_lighting_depth_register{std::numeric_limits<uint32_t>::max()};
inline void SetLightingDepthRegister(uint32_t register_index) {
  g_lighting_depth_register.store(register_index, std::memory_order_relaxed);
}
inline constexpr uint32_t TIMING_SLOT_COUNT = 4u;
inline constexpr uint64_t LAMP_READBACK_INTERVAL = 30u;
// A shadow frustum sample costs one 64-byte copy plus one CPU 4x4 inverse, so it runs on one frame out of every
// SHADOW_SAMPLE_INTERVAL and at most once per distinct depth-view/viewport group.
inline constexpr uint64_t SHADOW_SAMPLE_INTERVAL = 30u;
inline constexpr uint64_t SHADOW_SAMPLE_FRESH_FRAMES = SHADOW_SAMPLE_INTERVAL * 2u;
inline constexpr uint32_t SHADOW_SAMPLE_SLOTS = 4u;
// cb_scene c0..c49 are copied so resolutionScaling_g (c49, float 196) is included.
inline constexpr uint32_t SCENE_CB_COPY_BYTES = 800u;
inline constexpr size_t MAX_OVERLAP_KEYS = 16384u;
inline constexpr uint64_t COPY_FEEDBACK_MS = 2000u;

// Bound to the WRV Debug Log setting; the atomics below are its render-thread mirror.
inline float g_debug_log_enabled = 0.f;
inline std::atomic<bool> g_diag_enabled{false};
inline WrvDiagSnapshot g_wrv_snapshot;
inline std::atomic<uint64_t> g_copy_feedback_tick{0u};
inline std::atomic<uint32_t> g_copy_feedback_chars{0u};

inline void SyncDebugLog() {
  const bool enabled = g_debug_log_enabled >= 0.5f;
  g_diag_enabled.store(enabled, std::memory_order_relaxed);
  g_log_ring.enabled.store(enabled, std::memory_order_relaxed);
  // The profiler shares the Debug Log switch: with it on, the same timestamp ring serves the report rows.
  profiler::SetDebugLogMeasuring(enabled);
}

namespace internal {

struct QueryTriple {
  ID3D11Query* disjoint = nullptr;
  ID3D11Query* begin = nullptr;
  ID3D11Query* end = nullptr;
  bool open = false;
  bool pending = false;
};

struct StagingSlot {
  ID3D11Buffer* buffer = nullptr;
  uint32_t bytes = 0u;
  bool pending = false;
  uint32_t waiting_presents = 0u;
};

struct DrawCall {
  bool indexed = false;
  bool indirect = false;
  uint32_t count = 0u;
  uint32_t instance_count = 1u;
  uint32_t first = 0u;
  uint32_t vertex_offset = 0u;
  uint32_t first_instance = 0u;
  // DrawInstancedIndirect / DrawIndexedInstancedIndirect identity, forwarded to the WRV static capture cache.
  ID3D11Buffer* arguments = nullptr;
  uint32_t arguments_offset = 0u;
  uint32_t indirect_draw_count = 0u;
};

struct VertexShaderInfo {
  uint32_t hash = 0u;
  falcom_world::contract::VsView view = falcom_world::contract::VsView::Other;
  falcom_world::contract::VsClass vs_class = falcom_world::contract::VsClass::Unclassified;
  int32_t shadow_cb_slot = -1;
  int32_t scene_cb_slot = -1;
  // Light-view shader whose cb_shadow starts with shadowViewProj_g, so an identity binding makes SV_Position world space.
  bool shadow_world_compatible = false;
  // Output register index (1..6) of diffuse UV0 (TEXCOORD1.xy; TEXCOORD0 is world position) for probe capture, or -1.
  int32_t texcoord0_reg = -1;
};

struct PixelShaderInfo {
  falcom_world::contract::ForwardEnvVerdict verdict = falcom_world::contract::ForwardEnvVerdict::No;
  // True when neither the o1.w (Sora) nor the o1.z (Kai) flag word is a literal, i.e. the shader computes it.
  bool computed_flag = false;
  int32_t gbuffer_flag = -1;
  bool alpha_tested = false;
  // Forward-lit character/glass/transparent PS: excluded from G-buffer static voxel capture.
  bool non_static_caster = false;
  // M3.24p: a Kai forward water PS whose Pass 1 draw can be reissued for the procedural wave normal, detected from its
  // own DXBC reflection with no hardcoded shader hash.
  bool water_wave_compatible = false;
  // True when the pixel shader binds a Texture2D SRV at register t1 (2-layer wall overlay blend).
  bool has_tex1 = false;
};

struct ShaderCache {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, VertexShaderInfo> vertex;
  std::unordered_map<uint64_t, PixelShaderInfo> pixel;
};

// cb_shadow.shadowViewProj_g for one shadow depth-view/viewport group, copied on a sample frame.
struct ShadowSample {
  StagingSlot slot = {};
  uint32_t first_constant = 0u;
};

struct RenderState {
  uint64_t frame = 0u;
  uint64_t draws_observed = 0u;
  uint64_t frame_lighting_draws = 0u;
  uint64_t frame_water_draws = 0u;
  uint64_t frame_shadow_draws = 0u;
  uint64_t frame_shadow_indirect_draws = 0u;
  uint64_t frame_gbuffer_draws = 0u;
  uint64_t frame_gbuffer_indirect_draws = 0u;
  uint64_t frame_forward_draws = 0u;
  uint64_t frame_glass_draws = 0u;
  uint64_t frame_opaque_draws = 0u;
  uint64_t frame_pre_water_glass = 0u;
  uint64_t frame_post_water_glass = 0u;
  uint32_t frame_max_rtvs = 0u;
  uint32_t frame_rt0_fmt = 0u;
  // ps_hash -> computed G-buffer flag, for every forward-environment shader drawn this frame.
  std::unordered_map<uint32_t, bool> frame_forward_shaders = {};
  // Distinct RT0 handles written by blended forward-environment draws this frame.
  std::unordered_set<uint64_t> frame_glass_rt0 = {};
  std::unordered_set<uint64_t> shadow_keys = {};
  std::unordered_set<uint64_t> gbuffer_keys = {};
  std::unordered_set<uint64_t> frame_shadow_groups = {};

  uint64_t frame_producer_draws = 0u;
  uint32_t frame_producer_rtv_count = 0u;
  bool frame_producer_before_lighting = false;

  bool lighting_seen = false;
  bool water_seen = false;
  bool forward_seen = false;
  bool present_seen = false;
  uint32_t lighting_ps_hash = 0u;
  uint32_t water_ssr_ps_hash = 0u;
  uint32_t free_srv_slots_verified = 0u;
  uint64_t kai_ssgi_t9_resource = 0u;
  uint32_t kai_ssgi_producer_hash = 0u;
  float kai_ssgi_producer_gpu_ms = 0.f;
  uint32_t kai_ssgi_t9_width = 0u;
  uint32_t kai_ssgi_t9_height = 0u;
  uint32_t kai_ssgi_t9_format = 0u;

  uint32_t depth_w = 0u;
  uint32_t depth_h = 0u;
  uint32_t depth_fmt = 0u;
  bool depth_inverted = false;
  float view_proj[16] = {};
  bool view_proj_valid = false;

  // camera position = viewInv_g translation, cb_scene floats 19 / 23 / 27 (c4.w, c5.w, c6.w); camera_back is the
  // view z axis (floats 18 / 22 / 26), which points behind the camera.
  float camera_pos[3] = {};
  float camera_back[3] = {};
  bool camera_valid = false;
  // lightDirection_g points from the light to the scene, so the sun sits opposite it.
  uint32_t sun_azimuth_mask = 0u;
  // Unit direction toward the sun and the game's sun colour, published to the WRV relight constants.
  float sun_dir[3] = {};
  float sun_color[3] = {};
  // Horizontal sectors 45 degrees wide, one bit per sector, around the camera.
  uint32_t lamp_azimuth_mask = 0u;
  float resolution_scaling[2] = {};

  uint64_t lamp_sample_frame = std::numeric_limits<uint64_t>::max();
  bool lamp_sample_valid = false;
  uint64_t lamp_total_count = 0u;
  uint64_t lamp_off_frustum_count = 0u;
  uint64_t lamps_behind_cam = 0u;

  uint32_t swapchain_w = 0u;
  uint32_t swapchain_h = 0u;
  uint32_t swapchain_fmt = 0u;
  std::string adapter_desc;

  std::array<QueryTriple, TIMING_SLOT_COUNT> timing_slots = {};
  uint32_t timing_slot = 0u;
  bool frame_timing_open = false;
  float total_ms = 0.f;

  // The producer timestamp ring: every sample starts at a producer draw and ends at the next observed command.
  std::array<QueryTriple, TIMING_SLOT_COUNT> producer_timings = {};
  uint32_t producer_slot = 0u;
  uint32_t producer_samples = 0u;
  float producer_ms_ema = 0.f;
  const char* producer_close = "none";
  uint32_t producer_close_hash = 0u;

  std::array<ShadowSample, SHADOW_SAMPLE_SLOTS> shadow_samples = {};
  std::unordered_set<uint64_t> frame_shadow_sample_keys = {};
  std::unordered_set<uint64_t> shadow_dsv_logged = {};
  uint32_t shadow_octant_mask = 0u;
  uint64_t shadow_octant_frame = 0u;
  uint32_t shadow_dsv_width = 0u;
  uint32_t shadow_dsv_height = 0u;
  uint32_t shadow_dsv_array_size = 0u;
  uint32_t shadow_tex_array_size = 0u;

  StagingSlot cb_staging = {};
  StagingSlot lamps_staging = {};
  uint32_t cb_first_constant = 0u;
  uint64_t cb_copy_frame = std::numeric_limits<uint64_t>::max();
  uint64_t lamps_copy_frame = std::numeric_limits<uint64_t>::max();
};

inline RenderState g_render;
inline ShaderCache g_shaders;

inline bool EnsureQueryTriple(ID3D11Device* device, QueryTriple* triple) {
  if (triple->disjoint != nullptr) return true;
  if (device == nullptr) return false;
  const D3D11_QUERY_DESC disjoint_desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
  const D3D11_QUERY_DESC timestamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
  HRESULT result = device->CreateQuery(&disjoint_desc, &triple->disjoint);
  if (SUCCEEDED(result)) result = device->CreateQuery(&timestamp_desc, &triple->begin);
  if (SUCCEEDED(result)) result = device->CreateQuery(&timestamp_desc, &triple->end);
  if (FAILED(result)) {
    if (triple->disjoint != nullptr) triple->disjoint->Release();
    if (triple->begin != nullptr) triple->begin->Release();
    if (triple->end != nullptr) triple->end->Release();
    triple->disjoint = nullptr;
    triple->begin = nullptr;
    triple->end = nullptr;
    return false;
  }
  return true;
}

inline void QueryTripleBegin(ID3D11DeviceContext* context, QueryTriple* triple) {
  if (triple->open || triple->pending) return;
  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (EnsureQueryTriple(device, triple)) {
    context->Begin(triple->disjoint);
    context->End(triple->begin);
    triple->open = true;
  }
  if (device != nullptr) device->Release();
}

inline void QueryTripleEnd(ID3D11DeviceContext* context, QueryTriple* triple) {
  if (!triple->open) return;
  context->End(triple->end);
  context->End(triple->disjoint);
  triple->open = false;
  triple->pending = true;
}

// Returns the measured milliseconds, or -1 while the GPU result is not ready.
inline double QueryTriplePoll(ID3D11DeviceContext* context, QueryTriple* triple) {
  if (!triple->pending) return -1.0;
  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
  const HRESULT disjoint_result = context->GetData(triple->disjoint, &disjoint, sizeof(disjoint),
                                                   D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if (disjoint_result == S_FALSE) return -1.0;
  triple->pending = false;
  if (disjoint_result != S_OK || disjoint.Disjoint || disjoint.Frequency == 0u) return -1.0;
  UINT64 begin = 0u;
  UINT64 end = 0u;
  if (context->GetData(triple->begin, &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
      || context->GetData(triple->end, &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK
      || end <= begin) {
    return -1.0;
  }
  return static_cast<double>(end - begin) * 1000.0 / static_cast<double>(disjoint.Frequency);
}

inline void BeginFrameTiming(ID3D11DeviceContext* context) {
  if (g_render.frame_timing_open) return;
  for (uint32_t attempt = 0u; attempt < TIMING_SLOT_COUNT; ++attempt) {
    const uint32_t index = (g_render.timing_slot + attempt) % TIMING_SLOT_COUNT;
    QueryTriple& slot = g_render.timing_slots[index];
    if (slot.pending || slot.open) continue;
    QueryTripleBegin(context, &slot);
    if (!slot.open) return;
    g_render.timing_slot = (index + 1u) % TIMING_SLOT_COUNT;
    g_render.frame_timing_open = true;
    return;
  }
}

inline void BeginProducerTiming(ID3D11DeviceContext* context) {
  for (uint32_t attempt = 0u; attempt < TIMING_SLOT_COUNT; ++attempt) {
    const uint32_t index = (g_render.producer_slot + attempt) % TIMING_SLOT_COUNT;
    QueryTriple& slot = g_render.producer_timings[index];
    if (slot.pending || slot.open) continue;
    QueryTripleBegin(context, &slot);
    if (!slot.open) return;
    g_render.producer_slot = (index + 1u) % TIMING_SLOT_COUNT;
    return;
  }
}

// The producer timestamp is closed by the next observed command, which is the resolution this hook set allows. The
// closing command and its pixel shader hash are published so the gap (copies, clears, mips, deferred lists) stays
// visible instead of being reported as producer time.
inline void CloseProducerTiming(ID3D11DeviceContext* context, const char* command, uint32_t ps_hash) {
  for (QueryTriple& slot : g_render.producer_timings) {
    if (!slot.open) continue;
    QueryTripleEnd(context, &slot);
    g_render.producer_close = command;
    g_render.producer_close_hash = ps_hash;
  }
}

inline bool EnsureStaging(ID3D11Device* device, StagingSlot* slot, uint32_t bytes) {
  if (slot->buffer != nullptr && slot->bytes == bytes) return true;
  if (slot->buffer != nullptr) {
    slot->buffer->Release();
    slot->buffer = nullptr;
  }
  slot->bytes = 0u;
  slot->pending = false;
  if (device == nullptr || bytes == 0u) return false;
  const D3D11_BUFFER_DESC desc = {
      .ByteWidth = bytes,
      .Usage = D3D11_USAGE_STAGING,
      .BindFlags = 0u,
      .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
      .MiscFlags = 0u,
      .StructureByteStride = 0u,
  };
  if (FAILED(device->CreateBuffer(&desc, nullptr, &slot->buffer))) return false;
  slot->bytes = bytes;
  return true;
}

inline bool IsKnownHash(uint32_t hash, const std::array<uint32_t, 4>& hashes) {
  return std::find(hashes.begin(), hashes.end(), hash) != hashes.end();
}

// Horizontal octant of a direction around the camera, 45 degrees per sector.
inline uint32_t AzimuthOctantBit(float x, float z) {
  if (!std::isfinite(x) || !std::isfinite(z)) return 0u;
  const float turns = std::atan2(x, z) * (1.f / (2.f * 3.14159265358979323846f)) + 0.5f;
  return 1u << (static_cast<uint32_t>(turns * 8.f) % 8u);
}

// Gauss-Jordan inverse of a general 4x4 in the row-major float[16] layout of a cbuffer matrix. cb_shadow's
// shadowViewProj_g is a projection matrix, so the affine-only world/bvh/pool_transform.hpp inverse does not apply.
inline bool InvertMatrix4x4(const float* matrix, float* out) {
  float augmented[4][8] = {};
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 4; ++column) {
      augmented[row][column] = matrix[row * 4 + column];
    }
    augmented[row][4 + row] = 1.f;
  }
  for (int column = 0; column < 4; ++column) {
    int pivot = column;
    for (int row = column + 1; row < 4; ++row) {
      if (std::fabs(augmented[row][column]) > std::fabs(augmented[pivot][column])) pivot = row;
    }
    if (std::fabs(augmented[pivot][column]) < 1e-12f) return false;
    if (pivot != column) {
      for (int element = 0; element < 8; ++element) {
        std::swap(augmented[column][element], augmented[pivot][element]);
      }
    }
    const float scale = 1.f / augmented[column][column];
    for (int element = 0; element < 8; ++element) augmented[column][element] *= scale;
    for (int row = 0; row < 4; ++row) {
      if (row == column) continue;
      const float factor = augmented[row][column];
      if (factor == 0.f) continue;
      for (int element = 0; element < 8; ++element) augmented[row][element] -= factor * augmented[column][element];
    }
  }
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 4; ++column) out[row * 4 + column] = augmented[row][4 + column];
  }
  return true;
}

// Projects the eight corners of the shadow clip volume back to world space and sets the horizontal octant each one
// occupies around the camera. This is the only source of shadow_octants; sun and lamp positions never feed it.
// cbuffer matrix convention: stored float 4*i is column i of the game's matrix, and the shader computes
// clip_i = dot(worldPos4, column_i), i.e. clip = M * world. The stored array is therefore M row by row, so world is
// M^-1 * clip, which is inverse[column * 4 + row] * clip[row].
inline void AccumulateShadowOctants(const float* matrix, uint32_t* mask) {
  if (!g_render.camera_valid) return;
  float inverse[16] = {};
  if (!InvertMatrix4x4(matrix, inverse)) return;
  for (uint32_t corner = 0u; corner < 8u; ++corner) {
    const float clip[4] = {
        (corner & 1u) != 0u ? 1.f : -1.f,
        (corner & 2u) != 0u ? 1.f : -1.f,
        (corner & 4u) != 0u ? 1.f : 0.f,
        1.f,
    };
    float world[4] = {};
    for (uint32_t column = 0u; column < 4u; ++column) {
      for (uint32_t row = 0u; row < 4u; ++row) {
        world[column] += inverse[column * 4u + row] * clip[row];
      }
    }
    if (std::fabs(world[3]) < 1e-9f) continue;
    *mask |= AzimuthOctantBit(world[0] / world[3] - g_render.camera_pos[0],
                              world[2] / world[3] - g_render.camera_pos[2]);
  }
}

// Returns zero when the draw has no geometry identity to compare (no vertex or index buffer bound), so an empty
// key never enters the shadow/G-buffer overlap ratio.
inline uint64_t OverlapKey(ID3D11DeviceContext* context, const DrawCall& call) {
  ID3D11Buffer* vb = nullptr;
  UINT vb_stride = 0u;
  UINT vb_offset = 0u;
  context->IAGetVertexBuffers(0u, 1u, &vb, &vb_stride, &vb_offset);
  ID3D11Buffer* ib = nullptr;
  DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
  UINT ib_offset = 0u;
  context->IAGetIndexBuffer(&ib, &ib_format, &ib_offset);
  if (vb != nullptr) vb->Release();
  if (ib != nullptr) ib->Release();
  if (vb == nullptr && ib == nullptr) return 0u;
  uint64_t key = 0x9E3779B97F4A7C15ull;
  const auto mix = [&key](uint64_t value) {
    key ^= value + 0x9E3779B97F4A7C15ull + (key << 6u) + (key >> 2u);
  };
  mix(reinterpret_cast<uintptr_t>(vb));
  mix(reinterpret_cast<uintptr_t>(ib));
  mix(static_cast<uint64_t>(vb_offset) << 32u | ib_offset);
  mix(static_cast<uint64_t>(call.first) << 32u | call.count);
  return key;
}

inline void ObserveLightingDraw(ID3D11DeviceContext* context, uint32_t ps_hash, const DrawCall& call) {
  // The depth dims, the cb_scene readback and the lighting hash are what the WRV image uses (screen sizing, depth
  // polarity, view-projection for the lamp frustum, camera/sun for the relight constants). The t51..t53 check, the t9
  // target and the M0 lamp readback only feed the report and the census, so they follow the debug log.
  const bool diag = g_diag_enabled.load(std::memory_order_relaxed);
  const uint32_t depth_register = g_lighting_depth_register.load(std::memory_order_relaxed);
  if (depth_register != std::numeric_limits<uint32_t>::max()) {
    ID3D11ShaderResourceView* depth_srv = nullptr;
    context->PSGetShaderResources(depth_register, 1u, &depth_srv);
    if (depth_srv != nullptr) {
      ID3D11Resource* resource = nullptr;
      depth_srv->GetResource(&resource);
      if (resource != nullptr) {
        D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        resource->GetType(&dimension);
        if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
          D3D11_TEXTURE2D_DESC desc = {};
          static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
          g_render.depth_w = desc.Width;
          g_render.depth_h = desc.Height;
          g_render.depth_fmt = static_cast<uint32_t>(desc.Format);
        }
        resource->Release();
      }
      depth_srv->Release();
    }
  }

  // t51..t53 must be unbound in the game's lighting shader; that is the
  // collision-free A/B guarantee M2 and M3 rely on.
  uint32_t free_mask = 0u;
  if (diag) {
    std::array<ID3D11ShaderResourceView*, 3> reserved = {};
    context->PSGetShaderResources(51u, 3u, reserved.data());
    for (uint32_t index = 0u; index < reserved.size(); ++index) {
      if (reserved[index] == nullptr) {
        free_mask |= (1u << index);
      } else {
        reserved[index]->Release();
      }
    }

    ID3D11ShaderResourceView* ssgi_srv = nullptr;
    context->PSGetShaderResources(9u, 1u, &ssgi_srv);
    if (ssgi_srv != nullptr) {
      ID3D11Resource* resource = nullptr;
      ssgi_srv->GetResource(&resource);
      if (resource != nullptr) {
        g_render.kai_ssgi_t9_resource = reinterpret_cast<uintptr_t>(resource);
        D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        resource->GetType(&dimension);
        if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
          D3D11_TEXTURE2D_DESC desc = {};
          static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
          g_render.kai_ssgi_t9_width = desc.Width;
          g_render.kai_ssgi_t9_height = desc.Height;
          g_render.kai_ssgi_t9_format = static_cast<uint32_t>(desc.Format);
        }
        resource->Release();
      }
      ssgi_srv->Release();
    }
  }

  // cb_scene: projection (float 32), view-projection (float 64), viewInv_g (float 16) and
  // resolutionScaling_g (float 196) drive the depth polarity, the lamp test and the reported scale. D3D11.1 exposes
  // the first constant of the bound range, so the copied subrange starts where the shader's range starts.
  if (g_render.cb_copy_frame != g_render.frame) {
    ID3D11Buffer* cb = nullptr;
    UINT first_constant = 0u;
    UINT constant_count = 0u;
    ID3D11DeviceContext1* context1 = nullptr;
    if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
      context1->PSGetConstantBuffers1(falcom_world::contract::kSceneCbSlot, 1u, &cb, &first_constant, &constant_count);
      context1->Release();
    } else {
      context->PSGetConstantBuffers(falcom_world::contract::kSceneCbSlot, 1u, &cb);
    }
    if (cb != nullptr && !g_render.cb_staging.pending) {
      D3D11_BUFFER_DESC desc = {};
      cb->GetDesc(&desc);
      const uint32_t offset = first_constant * 16u;
      const uint32_t bytes = desc.ByteWidth > offset
          ? std::min<uint32_t>(desc.ByteWidth - offset, SCENE_CB_COPY_BYTES)
          : 0u;
      ID3D11Device* device = nullptr;
      context->GetDevice(&device);
      if (bytes != 0u && EnsureStaging(device, &g_render.cb_staging, bytes)) {
        const D3D11_BOX box = {.left = offset, .top = 0u, .front = 0u,
                               .right = offset + bytes, .bottom = 1u, .back = 1u};
        context->CopySubresourceRegion(g_render.cb_staging.buffer, 0u, 0u, 0u, 0u, cb, 0u, &box);
        g_render.cb_staging.pending = true;
        g_render.cb_staging.waiting_presents = 0u;
        g_render.cb_first_constant = first_constant;
        g_render.cb_copy_frame = g_render.frame;
      }
      if (device != nullptr) device->Release();
    }
    if (cb != nullptr) cb->Release();
  }

  if (diag && g_render.frame % LAMP_READBACK_INTERVAL == 0u && g_render.lamp_sample_frame != g_render.frame
      && !g_render.lamps_staging.pending) {
    ID3D11ShaderResourceView* lights_srv = nullptr;
    context->PSGetShaderResources(falcom_world::game_lights::kLightingLightsRegister, 1u, &lights_srv);
    if (lights_srv != nullptr) {
      ID3D11Resource* resource = nullptr;
      lights_srv->GetResource(&resource);
      if (resource != nullptr) {
        D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        resource->GetType(&dimension);
        if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
          const D3D11_BUFFER_DESC desc = [resource]() {
            D3D11_BUFFER_DESC value = {};
            static_cast<ID3D11Buffer*>(resource)->GetDesc(&value);
            return value;
          }();
          ID3D11Device* device = nullptr;
          context->GetDevice(&device);
          if (EnsureStaging(device, &g_render.lamps_staging, desc.ByteWidth)) {
            const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u,
                                   .right = desc.ByteWidth, .bottom = 1u, .back = 1u};
            profiler::Begin(context, profiler::WrvGpuRow::COPY_LAMP_READBACK);
            context->CopySubresourceRegion(g_render.lamps_staging.buffer, 0u, 0u, 0u, 0u, resource, 0u, &box);
            profiler::End(context, profiler::WrvGpuRow::COPY_LAMP_READBACK);
            g_render.lamps_staging.pending = true;
            g_render.lamps_staging.waiting_presents = 0u;
          }
          if (device != nullptr) device->Release();
        }
        resource->Release();
      }
      lights_srv->Release();
    }
    g_render.lamp_sample_frame = g_render.frame;
  }

  if (!g_render.lighting_seen) {
    g_log_ring.Push(g_render.frame, "lighting",
                    std::format("ps=0x{:08X} free_t51_53={} depth_fmt={}", ps_hash, free_mask,
                                g_render.depth_fmt));
  }
  g_render.lighting_seen = true;
  g_render.lighting_ps_hash = ps_hash;
  if (diag) g_render.free_srv_slots_verified = free_mask;
  g_render.frame_lighting_draws += 1u;
  (void)call;
}

inline void ObserveWaterSsrDraw(uint32_t ps_hash) {
  if (!g_render.water_seen) {
    g_log_ring.Push(g_render.frame, "water", std::format("ps=0x{:08X}", ps_hash));
  }
  g_render.water_seen = true;
  g_render.water_ssr_ps_hash = ps_hash;
  g_render.frame_water_draws += 1u;
}

inline void ReadAdapterDescription(reshade::api::device* device) {
  if (!g_render.adapter_desc.empty() || device == nullptr) return;
  auto* native = static_cast<ID3D11Device*>(reinterpret_cast<void*>(static_cast<uintptr_t>(device->get_native())));
  if (native == nullptr) return;
  IDXGIDevice* dxgi_device = nullptr;
  IDXGIAdapter* adapter = nullptr;
  DXGI_ADAPTER_DESC desc = {};
  if (SUCCEEDED(native->QueryInterface(IID_PPV_ARGS(&dxgi_device)))) {
    if (SUCCEEDED(dxgi_device->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc))) {
      const int length = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nullptr, 0, nullptr, nullptr);
      if (length > 0) {
        std::string text(static_cast<size_t>(length - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, text.data(), length, nullptr, nullptr);
        g_render.adapter_desc = std::move(text);
      }
    }
  }
  if (adapter != nullptr) adapter->Release();
  if (dxgi_device != nullptr) dxgi_device->Release();
}

inline void PollConstantBufferReadback(ID3D11DeviceContext* context) {
  StagingSlot& slot = g_render.cb_staging;
  if (!slot.pending) return;
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT result = context->Map(slot.buffer, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == S_OK) {
    const auto* data = static_cast<const float*>(mapped.pData);
    const uint32_t first = g_render.cb_first_constant * 4u;
    const uint32_t available = slot.bytes / static_cast<uint32_t>(sizeof(float));
    // Indexes below are absolute cb_scene float indexes; the staged range starts at first_constant.
    const auto read = [data, first, available](uint32_t index, uint32_t count) -> const float* {
      return (data != nullptr && index >= first && index - first + count <= available) ? data + (index - first)
                                                                                       : nullptr;
    };
    if (const float* projection = read(32u, 12u); projection != nullptr) {
      // Reversed-Z inverts the depth mapping, not the projection's xy block.
      g_render.depth_inverted = std::abs(projection[10u]) < 0.5f;
    }
    if (const float* view_projection = read(64u, 16u); view_projection != nullptr) {
      std::memcpy(g_render.view_proj, view_projection, sizeof(g_render.view_proj));
      g_render.view_proj_valid = true;
    }
    if (const float* view_inverse = read(16u, 12u); view_inverse != nullptr) {
      // viewInv_g columns 0..2: their .w is the camera position, their .z the view axis pointing behind it.
      g_render.camera_pos[0] = view_inverse[3u];
      g_render.camera_pos[1] = view_inverse[7u];
      g_render.camera_pos[2] = view_inverse[11u];
      g_render.camera_back[0] = view_inverse[2u];
      g_render.camera_back[1] = view_inverse[6u];
      g_render.camera_back[2] = view_inverse[10u];
      g_render.camera_valid = true;
    }
    // lightDirection_g points from the light to the scene, so the sun sits opposite it.
    // It is zero when there is no sun this frame, which must not produce an octant.
    if (const float* light = read(104u, 3u); light != nullptr) {
      const float sun_x = -light[0u];
      const float sun_y = -light[1u];
      const float sun_z = -light[2u];
      g_render.sun_azimuth_mask =
          (std::abs(sun_x) + std::abs(sun_z) > 1e-6f) ? AzimuthOctantBit(sun_x, sun_z) : 0u;
      const float length = std::sqrt(sun_x * sun_x + sun_y * sun_y + sun_z * sun_z);
      if (length > 1e-6f) {
        g_render.sun_dir[0] = sun_x / length;
        g_render.sun_dir[1] = sun_y / length;
        g_render.sun_dir[2] = sun_z / length;
      }
    }
    if (const float* light_color = read(100u, 3u); light_color != nullptr) {
      g_render.sun_color[0] = light_color[0];
      g_render.sun_color[1] = light_color[1];
      g_render.sun_color[2] = light_color[2];
    }
    if (const float* scaling = read(196u, 2u); scaling != nullptr) {
      g_render.resolution_scaling[0] = scaling[0u];
      g_render.resolution_scaling[1] = scaling[1u];
    }
    context->Unmap(slot.buffer, 0u);
    slot.pending = false;
    slot.waiting_presents = 0u;
  } else if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
    slot.waiting_presents += 1u;
    if (slot.waiting_presents > 8u) {
      slot.pending = false;
      slot.waiting_presents = 0u;
    }
  }
}

inline void PollLampReadback(ID3D11DeviceContext* context) {
  StagingSlot& slot = g_render.lamps_staging;
  if (!slot.pending) return;
  if (!g_render.view_proj_valid) return;
  D3D11_MAPPED_SUBRESOURCE mapped = {};
  const HRESULT result = context->Map(slot.buffer, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
  if (result == S_OK) {
    std::array<std::array<float, 4>, 6> planes = {};
    uint32_t plane_count = 0u;
    bool frustum_valid = true;
    for (uint32_t plane_index = 0u; plane_index < 6u; ++plane_index) {
      std::array<float, 4> plane = {};
      if (plane_index == 4u) {
        std::memcpy(plane.data(), &g_render.view_proj[8u], sizeof(plane));
      } else if (plane_index == 5u) {
        for (uint32_t element = 0u; element < 4u; ++element) {
          plane[element] = g_render.view_proj[12u + element] - g_render.view_proj[8u + element];
        }
      } else {
        const uint32_t column = plane_index >> 1u;
        const float sign = ((plane_index & 1u) == 0u ? 1.f : -1.f);
        for (uint32_t element = 0u; element < 4u; ++element) {
          plane[element] = g_render.view_proj[12u + element] + sign * g_render.view_proj[column * 4u + element];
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
    if (frustum_valid) {
      const auto* records = static_cast<const falcom_world::game_lights::LightParamCpu*>(mapped.pData);
      const uint64_t record_count = slot.bytes / static_cast<uint32_t>(sizeof(falcom_world::game_lights::LightParamCpu));
      uint64_t lit_count = 0u;
      uint64_t off_frustum = 0u;
      uint64_t behind_cam = 0u;
      uint32_t shadow_azimuth_mask = 0u;
      for (uint64_t index = 0u; index < record_count; ++index) {
        const auto& record = records[index];
        const float color_max = std::max({record.color[0], record.color[1], record.color[2]});
        if (record.radius <= 0.f || color_max <= 0.f) continue;
        lit_count += 1u;
        if (record.shadowmap_index >= 0 && g_render.camera_valid) {
          shadow_azimuth_mask |= AzimuthOctantBit(record.pos[0] - g_render.camera_pos[0],
                                                  record.pos[2] - g_render.camera_pos[2]);
        }
        if (g_render.camera_valid) {
          const float offset[3] = {record.pos[0] - g_render.camera_pos[0],
                                   record.pos[1] - g_render.camera_pos[1],
                                   record.pos[2] - g_render.camera_pos[2]};
          if (offset[0] * g_render.camera_back[0] + offset[1] * g_render.camera_back[1]
                  + offset[2] * g_render.camera_back[2]
              > record.radius) {
            behind_cam += 1u;
          }
        }
        bool outside = false;
        for (uint32_t plane_index = 0u; plane_index < plane_count; ++plane_index) {
          const auto& plane = planes[plane_index];
          const float distance = plane[0] * record.pos[0] + plane[1] * record.pos[1] + plane[2] * record.pos[2] + plane[3];
          if (distance < -record.radius) {
            outside = true;
            break;
          }
        }
        if (outside) off_frustum += 1u;
      }
      g_render.lamp_total_count = lit_count;
      g_render.lamp_off_frustum_count = off_frustum;
      g_render.lamps_behind_cam = behind_cam;
      g_render.lamp_azimuth_mask = shadow_azimuth_mask;
      g_render.lamp_sample_valid = true;
      g_log_ring.Push(g_render.frame, "lamps",
                      std::format("records={} lit={} off_frustum={} behind_cam={}", record_count, lit_count,
                                  off_frustum, behind_cam));
    }
    context->Unmap(slot.buffer, 0u);
    slot.pending = false;
    slot.waiting_presents = 0u;
  } else if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
    slot.waiting_presents += 1u;
    if (slot.waiting_presents > 120u) {
      slot.pending = false;
      slot.waiting_presents = 0u;
    }
  }
}

// One shadow depth-view/viewport group: counts it, logs its shape the first time it is seen, and on a sample frame
// copies cb_shadow.shadowViewProj_g (c0..c3) so present can turn it into octants.
inline void SampleShadowFrustum(ID3D11DeviceContext* context, ID3D11DepthStencilView* dsv, int32_t shadow_cb_slot) {
  ID3D11Resource* resource = nullptr;
  dsv->GetResource(&resource);
  if (resource == nullptr) return;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t array_size = 0u;
  uint32_t texture_array_size = 0u;
  uint32_t first_slice = 0u;
  uint32_t format = 0u;
  D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  resource->GetType(&dimension);
  if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
    D3D11_TEXTURE2D_DESC desc = {};
    static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
    width = desc.Width;
    height = desc.Height;
    array_size = desc.ArraySize;
    texture_array_size = desc.ArraySize;
    format = static_cast<uint32_t>(desc.Format);
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
    dsv->GetDesc(&dsv_desc);
    if (dsv_desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY) {
      array_size = dsv_desc.Texture2DArray.ArraySize;
      first_slice = dsv_desc.Texture2DArray.FirstArraySlice;
    }
  }
  UINT viewport_count = 1u;
  D3D11_VIEWPORT viewport = {};
  context->RSGetViewports(&viewport_count, &viewport);

  uint64_t group_key = reinterpret_cast<uintptr_t>(resource) * 0x9E3779B97F4A7C15ull;
  group_key ^= (static_cast<uint64_t>(first_slice) << 32u) | (static_cast<uint64_t>(width) << 16u) | height;
  if (g_render.frame_shadow_groups.size() < 64u) g_render.frame_shadow_groups.insert(group_key);
  if (g_render.shadow_dsv_logged.size() < 64u && g_render.shadow_dsv_logged.insert(group_key).second) {
    // Every group is logged, but the reported shape is the largest-area group: the primary sun CSM at 2048 or 4096
    // describes the shadow path the game actually uses, while a first-seen 768x768x16 probe cascade would otherwise
    // win by declaration order alone.
    g_log_ring.Push(g_render.frame, "shadow",
                    std::format("dsv={}x{} fmt={} tex_array={} view_array={} slice={} viewport={}x{}", width, height,
                                format, texture_array_size, array_size, first_slice,
                                static_cast<uint32_t>(viewport.Width), static_cast<uint32_t>(viewport.Height)));
    const uint64_t area = static_cast<uint64_t>(width) * height;
    if (area > static_cast<uint64_t>(g_render.shadow_dsv_width) * g_render.shadow_dsv_height) {
      g_render.shadow_dsv_width = width;
      g_render.shadow_dsv_height = height;
      g_render.shadow_dsv_array_size = array_size;
      g_render.shadow_tex_array_size = texture_array_size;
    }
  }
  resource->Release();

  if (shadow_cb_slot < 0) return;
  if (g_render.frame % SHADOW_SAMPLE_INTERVAL != 0u) return;
  if (!g_render.frame_shadow_sample_keys.insert(group_key).second) return;
  if (g_render.frame_shadow_sample_keys.size() > SHADOW_SAMPLE_SLOTS) return;
  if (g_render.frame_shadow_sample_keys.size() == 1u) g_render.shadow_octant_mask = 0u;

  ShadowSample* sample = nullptr;
  for (auto& candidate : g_render.shadow_samples) {
    if (!candidate.slot.pending) {
      sample = &candidate;
      break;
    }
  }
  if (sample == nullptr) return;

  ID3D11Buffer* cb = nullptr;
  UINT first_constant = 0u;
  UINT constant_count = 0u;
  ID3D11DeviceContext1* context1 = nullptr;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->VSGetConstantBuffers1(static_cast<UINT>(shadow_cb_slot), 1u, &cb, &first_constant, &constant_count);
    context1->Release();
  } else {
    context->VSGetConstantBuffers(static_cast<UINT>(shadow_cb_slot), 1u, &cb);
  }
  if (cb == nullptr) return;
  D3D11_BUFFER_DESC cb_desc = {};
  cb->GetDesc(&cb_desc);
  const uint32_t offset = first_constant * 16u;
  const uint32_t bytes = cb_desc.ByteWidth >= offset + 64u ? 64u : 0u;
  ID3D11Device* device = nullptr;
  context->GetDevice(&device);
  if (bytes == 0u || !EnsureStaging(device, &sample->slot, bytes)) {
    if (device != nullptr) device->Release();
    cb->Release();
    g_log_ring.Push(g_render.frame, "shadow",
                    std::format("cb_shadow range starts at c{} ({} bytes); frustum not sampled", first_constant,
                                cb_desc.ByteWidth));
    return;
  }
  const D3D11_BOX box = {.left = offset, .top = 0u, .front = 0u,
                         .right = offset + bytes, .bottom = 1u, .back = 1u};
  context->CopySubresourceRegion(sample->slot.buffer, 0u, 0u, 0u, 0u, cb, 0u, &box);
  sample->slot.pending = true;
  sample->slot.waiting_presents = 0u;
  sample->first_constant = first_constant;
  if (device != nullptr) device->Release();
  cb->Release();
}

inline void PollShadowSamples(ID3D11DeviceContext* context) {
  uint32_t mask = 0u;
  bool sampled = false;
  for (auto& sample : g_render.shadow_samples) {
    if (!sample.slot.pending) continue;
    if (sample.first_constant != 0u) {
      sample.slot.pending = false;
      continue;
    }
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const HRESULT result = context->Map(sample.slot.buffer, 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
      sample.slot.waiting_presents += 1u;
      if (sample.slot.waiting_presents > 8u) {
        sample.slot.pending = false;
        sample.slot.waiting_presents = 0u;
      }
      continue;
    }
    if (result == S_OK) {
      const auto* matrix = static_cast<const float*>(mapped.pData);
      if (matrix != nullptr && sample.slot.bytes >= 16u * sizeof(float)) {
        AccumulateShadowOctants(matrix, &mask);
        sampled = true;
      }
      context->Unmap(sample.slot.buffer, 0u);
      sample.slot.pending = false;
      sample.slot.waiting_presents = 0u;
    }
  }
  if (sampled) {
    g_render.shadow_octant_mask |= mask;
    g_render.shadow_octant_frame = g_render.frame;
    g_log_ring.Push(g_render.frame, "shadow",
                    std::format("octants=0x{:02X} from shadowViewProj_g", g_render.shadow_octant_mask));
  }
}

inline void ObserveDraw(reshade::api::command_list* cmd_list, const DrawCall& call) {
  // The WRV backend depends on the same depth/camera/sun/classification pass, so observation also runs whenever a tier
  // is effective — including a debug view that implies Mid while WRV Quality is Off.
  if (!g_diag_enabled.load(std::memory_order_relaxed) && EffectiveTier() == 0u) return;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;

  // Only the lighting hash, its depth dims and the cb_scene readback serve the WRV image. Every counter, overlap key,
  // frustum sample and census block below exists for the report, the log ring or the M0 census, so a diag-off frame
  // classifies the draw, counts it and dispatches to the observer that keeps the image working.
  const bool diag = g_diag_enabled.load(std::memory_order_relaxed);
  const uint32_t ps_hash = renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::pixel_shader);
  if (diag) {
    CloseProducerTiming(context, "draw", ps_hash);
  }
  // The whole-frame GPU pair is the profiler's "frame GPU" row, so it runs whenever either measuring switch is on.
  if (diag || profiler::Measuring()) {
    BeginFrameTiming(context);
  }
  g_render.draws_observed += 1u;

  if (diag) {
    uint64_t vertex_pipeline = 0u;
    uint64_t pixel_pipeline = 0u;
    if (auto* shader_state = renodx::utils::shader::GetCurrentState(cmd_list); shader_state != nullptr) {
      vertex_pipeline = shader_state->stage_states[renodx::utils::shader::VERTEX_INDEX].pipeline.handle;
      pixel_pipeline = shader_state->stage_states[renodx::utils::shader::PIXEL_INDEX].pipeline.handle;
    }
    VertexShaderInfo vertex = {};
    PixelShaderInfo pixel = {};
    bool pixel_known = false;
    {
      const std::shared_lock lock(g_shaders.mutex);
      if (const auto found = g_shaders.vertex.find(vertex_pipeline); found != g_shaders.vertex.end()) {
        vertex = found->second;
      }
      if (const auto found = g_shaders.pixel.find(pixel_pipeline); found != g_shaders.pixel.end()) {
        pixel = found->second;
        pixel_known = true;
      }
    }
    const bool light_view = vertex.view == falcom_world::contract::VsView::Light;
    const bool camera_view = vertex.view == falcom_world::contract::VsView::Camera;
    const bool before_lighting = g_render.frame_lighting_draws == 0u;

    std::array<ID3D11RenderTargetView*, 8> rtvs = {};
    ID3D11DepthStencilView* dsv = nullptr;
    context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
    uint32_t rtv_count = 0u;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) rtv_count += 1u;
    }

    // Shadow passes bind a render target next to the depth view, so the light-view vertex shader is the discriminator.
    const bool shadow_candidate = dsv != nullptr && (light_view || rtv_count == 0u);
    const bool gbuffer_draw = dsv != nullptr && camera_view && rtv_count >= 2u;
    if (shadow_candidate) {
      g_render.frame_shadow_draws += 1u;
      if (call.indirect) {
        g_render.frame_shadow_indirect_draws += 1u;
      } else if (g_render.shadow_keys.size() < MAX_OVERLAP_KEYS) {
        if (const uint64_t key = OverlapKey(context, call); key != 0u) g_render.shadow_keys.insert(key);
      }
      SampleShadowFrustum(context, dsv, vertex.shadow_cb_slot);
    } else if (gbuffer_draw) {
      g_render.frame_gbuffer_draws += 1u;
      if (call.indirect) {
        g_render.frame_gbuffer_indirect_draws += 1u;
      } else if (g_render.gbuffer_keys.size() < MAX_OVERLAP_KEYS) {
        if (const uint64_t key = OverlapKey(context, call); key != 0u) g_render.gbuffer_keys.insert(key);
      }
    }

    // Forward t17: the shader's own reflection decides, not a stale SRV binding, and the block is independent of the
    // G-buffer block because Kai glass also writes four render targets.
    const bool known_pass = IsKnownHash(ps_hash, LIGHTING_HASHES) || IsKnownHash(ps_hash, WATER_SSR_HASHES);
    if (pixel_known && pixel.verdict == falcom_world::contract::ForwardEnvVerdict::ForwardEnv && !known_pass
        && rtv_count >= 1u) {
      ID3D11BlendState* blend = nullptr;
      FLOAT blend_factor[4] = {};
      UINT sample_mask = 0u;
      context->OMGetBlendState(&blend, blend_factor, &sample_mask);
      bool blend_enabled = false;
      if (blend != nullptr) {
        D3D11_BLEND_DESC desc = {};
        blend->GetDesc(&desc);
        blend_enabled = desc.RenderTarget[0].BlendEnable != FALSE;
        blend->Release();
      }
      g_render.frame_forward_draws += 1u;
      g_render.frame_forward_shaders[ps_hash] = pixel.computed_flag;
      g_render.frame_max_rtvs = std::max(g_render.frame_max_rtvs, rtv_count);
      if (g_render.frame_rt0_fmt == 0u && rtvs[0] != nullptr) {
        D3D11_RENDER_TARGET_VIEW_DESC desc = {};
        rtvs[0]->GetDesc(&desc);
        g_render.frame_rt0_fmt = static_cast<uint32_t>(desc.Format);
      }
      if (blend_enabled) {
        g_render.frame_glass_draws += 1u;
        // Two-pass glass shows up as blended forward draws on both sides of the water SSR draw.
        if (g_render.frame_water_draws != 0u) {
          g_render.frame_post_water_glass += 1u;
        } else {
          g_render.frame_pre_water_glass += 1u;
        }
        if (rtvs[0] != nullptr) {
          g_render.frame_glass_rt0.insert(reinterpret_cast<uintptr_t>(rtvs[0]));
        }
      } else {
        g_render.frame_opaque_draws += 1u;
      }
      if (!g_render.forward_seen) {
        g_render.forward_seen = true;
        g_log_ring.Push(g_render.frame, "forward",
                        std::format("first forward_env draw ps=0x{:08X} blended={} rtvs={} computed_flag={}", ps_hash,
                                    blend_enabled, rtv_count, pixel.computed_flag));
      }
    }

    // Kai t9 SSGI producer: any draw that writes the resource the lighting shader
    // samples at t9.
    if (g_render.kai_ssgi_t9_resource != 0u) {
      for (auto* rtv : rtvs) {
        if (rtv == nullptr) continue;
        ID3D11Resource* resource = nullptr;
        rtv->GetResource(&resource);
        if (resource != nullptr) {
          if (reinterpret_cast<uintptr_t>(resource) == g_render.kai_ssgi_t9_resource) {
            if (g_render.kai_ssgi_producer_hash == 0u) {
              g_log_ring.Push(g_render.frame, "ssgi", std::format("t9 producer ps=0x{:08X}", ps_hash));
            }
            g_render.kai_ssgi_producer_hash = ps_hash;
            g_render.frame_producer_draws += 1u;
            if (g_render.frame_producer_draws == 1u) {
              g_render.frame_producer_rtv_count = rtv_count;
              g_render.frame_producer_before_lighting = before_lighting;
            }
            BeginProducerTiming(context);
          }
          resource->Release();
        }
      }
    }

    for (auto* rtv : rtvs) {
      if (rtv != nullptr) rtv->Release();
    }
    if (dsv != nullptr) dsv->Release();
  }

  if (IsKnownHash(ps_hash, LIGHTING_HASHES)) {
    ObserveLightingDraw(context, ps_hash, call);
  } else if (IsKnownHash(ps_hash, WATER_SSR_HASHES)) {
    ObserveWaterSsrDraw(ps_hash);
  }
}

// Compute dispatches that write the t9 resource identify the Kai SSGI producer.
inline void ObserveDispatch(reshade::api::command_list* cmd_list) {
  if (!g_diag_enabled.load(std::memory_order_relaxed)) return;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  const uint32_t producer_hash =
      renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::compute_shader);
  CloseProducerTiming(context, "dispatch", producer_hash);
  if (g_render.kai_ssgi_t9_resource == 0u) return;
  std::array<ID3D11UnorderedAccessView*, 8> uavs = {};
  context->CSGetUnorderedAccessViews(0u, static_cast<UINT>(uavs.size()), uavs.data());
  for (auto* uav : uavs) {
    if (uav == nullptr) continue;
    ID3D11Resource* resource = nullptr;
    uav->GetResource(&resource);
    if (resource != nullptr) {
      if (reinterpret_cast<uintptr_t>(resource) == g_render.kai_ssgi_t9_resource) {
        if (g_render.kai_ssgi_producer_hash == 0u) {
          g_log_ring.Push(g_render.frame, "ssgi", std::format("t9 producer cs=0x{:08X}", producer_hash));
        }
        g_render.kai_ssgi_producer_hash = producer_hash;
        g_render.frame_producer_draws += 1u;
        if (g_render.frame_producer_draws == 1u) {
          g_render.frame_producer_rtv_count = 0u;
          g_render.frame_producer_before_lighting = g_render.frame_lighting_draws == 0u;
        }
        BeginProducerTiming(context);
      }
      resource->Release();
    }
    uav->Release();
  }
}

inline void PublishSnapshot() {
  WrvM0Census census = {};
  census.device_api = static_cast<uint32_t>(reshade::api::device_api::d3d11);
  census.adapter_desc = g_render.adapter_desc;
  census.swapchain_w = g_render.swapchain_w;
  census.swapchain_h = g_render.swapchain_h;
  census.swapchain_fmt = g_render.swapchain_fmt;
  census.depth_w = g_render.depth_w;
  census.depth_h = g_render.depth_h;
  census.depth_fmt = g_render.depth_fmt;
  census.depth_inverted = g_render.depth_inverted;
  census.lighting_ps_hash = g_render.lighting_ps_hash;
  census.water_ssr_ps_hash = g_render.water_ssr_ps_hash;
  census.free_srv_slots_verified = g_render.free_srv_slots_verified;
  census.kai_ssgi_t9_res_handle = g_render.kai_ssgi_t9_resource;
  census.kai_ssgi_producer_hash = g_render.kai_ssgi_producer_hash;
  census.kai_ssgi_producer_gpu_ms = g_render.kai_ssgi_producer_gpu_ms;
  census.kai_ssgi_producer_draws = g_render.frame_producer_draws;
  census.kai_ssgi_producer_rtv_count = g_render.frame_producer_rtv_count;
  census.kai_ssgi_producer_before_lighting = g_render.frame_producer_before_lighting;
  census.kai_ssgi_producer_samples = g_render.producer_samples;
  census.kai_ssgi_producer_close = g_render.producer_close;
  census.kai_ssgi_producer_close_hash = g_render.producer_close_hash;
  census.kai_ssgi_t9_width = g_render.kai_ssgi_t9_width;
  census.kai_ssgi_t9_height = g_render.kai_ssgi_t9_height;
  census.kai_ssgi_t9_format = g_render.kai_ssgi_t9_format;
  census.shadow_draw_count = g_render.frame_shadow_draws;
  census.gbuffer_draw_count = g_render.frame_gbuffer_draws;
  census.shadow_indirect_draws = g_render.frame_shadow_indirect_draws;
  census.gbuffer_indirect_draws = g_render.frame_gbuffer_indirect_draws;
  const size_t total_keys = g_render.shadow_keys.size() + g_render.gbuffer_keys.size();
  if (total_keys != 0u) {
    size_t intersection = 0u;
    for (const uint64_t key : g_render.gbuffer_keys) {
      if (g_render.shadow_keys.contains(key)) intersection += 1u;
    }
    const size_t shared = g_render.shadow_keys.size() + g_render.gbuffer_keys.size() - intersection;
    census.vb_ib_overlap_ratio = shared != 0u ? static_cast<float>(intersection) / static_cast<float>(shared) : 0.f;
  }
  // shadow_octants only ever holds shadow-frustum data. A sample is published while it is fresh; with no shadow
  // frustum sampled, the mask stays zero and the reason code says so.
  const bool shadow_sample_fresh = g_render.shadow_octant_frame != 0u
      && g_render.frame >= g_render.shadow_octant_frame
      && g_render.frame - g_render.shadow_octant_frame <= SHADOW_SAMPLE_FRESH_FRAMES;
  const uint32_t shadow_octant_mask = shadow_sample_fresh ? g_render.shadow_octant_mask : 0u;
  census.shadow_azimuth_coverage_8octants = shadow_octant_mask;
  census.shadow_octants_sample_frame = g_render.shadow_octant_frame;
  census.sun_azimuth_mask = g_render.sun_azimuth_mask;
  census.lamp_azimuth_mask = g_render.lamp_azimuth_mask;
  census.shadow_dsv_groups = static_cast<uint32_t>(g_render.frame_shadow_groups.size());
  census.shadow_dsv_width = g_render.shadow_dsv_width;
  census.shadow_dsv_height = g_render.shadow_dsv_height;
  census.shadow_dsv_array_size = g_render.shadow_dsv_array_size;
  census.shadow_tex_array_size = g_render.shadow_tex_array_size;
  census.lamp_total_count = g_render.lamp_total_count;
  census.lamp_off_frustum_count = g_render.lamp_off_frustum_count;
  census.lamps_behind_cam = g_render.lamps_behind_cam;
  census.pre_water_glass_draws = g_render.frame_pre_water_glass;
  census.post_water_glass_draws = g_render.frame_post_water_glass;
  census.fwd_t17_glass_rt0_variants = static_cast<uint32_t>(g_render.frame_glass_rt0.size());
  census.fwd_t17_glass_draws = g_render.frame_glass_draws;
  census.fwd_t17_opaque_draws = g_render.frame_opaque_draws;
  // Two passes only when blended forward draws appear on both sides of the water SSR draw.
  census.fwd_t17_glass_pass_count = (g_render.frame_pre_water_glass != 0u ? 1u : 0u)
      + (g_render.frame_post_water_glass != 0u ? 1u : 0u);
  census.fwd_t17_rt0_fmt = g_render.frame_rt0_fmt;
  census.fwd_t17_max_rtvs = g_render.frame_max_rtvs;
  uint32_t computed_flags = 0u;
  for (const auto& entry : g_render.frame_forward_shaders) {
    if (entry.second) computed_flags += 1u;
  }
  census.fwd_t17_computed_o1w_shaders = computed_flags;
  census.resolution_scaling_g = g_render.resolution_scaling[0];
  census.resolution_scaling_g_y = g_render.resolution_scaling[1];

  census.reason_codes[0] = WrvReasonName(g_render.lighting_seen ? WrvReasonCode::NONE : WrvReasonCode::NO_LIGHTING_DRAW);
  census.reason_codes[1] = WrvReasonName(g_render.water_seen ? WrvReasonCode::NONE : WrvReasonCode::NO_WATER_SSR_DRAW);
  census.reason_codes[2] =
      WrvReasonName(g_render.frame_shadow_draws != 0u ? WrvReasonCode::NONE : WrvReasonCode::NO_SHADOW_DRAWS);
  census.reason_codes[3] =
      WrvReasonName(g_render.frame_forward_draws != 0u ? WrvReasonCode::NONE : WrvReasonCode::NO_FORWARD_T17_DRAWS);
  const bool kai_lighting = g_render.lighting_ps_hash == 0x430ED091u || g_render.lighting_ps_hash == 0xF6C55E5Fu;
  if (kai_lighting) {
    census.reason_codes[4] = WrvReasonName(g_render.kai_ssgi_producer_hash != 0u
                                               ? WrvReasonCode::NONE
                                               : WrvReasonCode::KAI_SSGI_PRODUCER_UNKNOWN);
  } else {
    census.reason_codes[4] = "none";
  }
  census.reason_codes[5] =
      WrvReasonName(g_render.lamp_sample_valid ? WrvReasonCode::NONE : WrvReasonCode::LAMP_READBACK_UNAVAILABLE);
  census.reason_codes[6] = WrvReasonName(shadow_octant_mask != 0u ? WrvReasonCode::NONE
                                                                  : WrvReasonCode::SHADOW_AZIMUTH_UNAVAILABLE);
  census.reason_codes[7] = WrvReasonName(g_diag_enabled.load(std::memory_order_relaxed) ? WrvReasonCode::NONE
                                                                                       : WrvReasonCode::DEBUG_LOG_OFF);
  census.reason_codes[8] =
      WrvReasonName(g_lighting_depth_register.load(std::memory_order_relaxed) == std::numeric_limits<uint32_t>::max()
                        ? WrvReasonCode::LIGHTING_DEPTH_REGISTER_UNKNOWN
                        : WrvReasonCode::NONE);

  uint32_t runtime_tier = 0u;
  uint32_t runtime_debug_view = 0u;
  uint32_t runtime_ao_mode = 0u;
  {
    const std::shared_lock runtime_lock(g_runtime_stats.mutex);
    runtime_tier = g_runtime_stats.tier;
    runtime_debug_view = g_runtime_stats.debug_view;
    runtime_ao_mode = g_runtime_stats.ao_mode;
    census.internal_depth_w = g_runtime_stats.internal_depth_w;
    census.internal_depth_h = g_runtime_stats.internal_depth_h;
    census.wrv_cascade_count = g_runtime_stats.cascade_count;
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      census.wrv_grid[axis] = g_runtime_stats.grid[axis];
    }
    census.wrv_voxel_size = g_runtime_stats.voxel_size;
    census.wrv_max_reach_m = g_runtime_stats.max_reach_m;
    census.wrv_lamp_reach_m = g_runtime_stats.lamp_reach_m;
    census.wrv_volume_bytes = g_runtime_stats.volume_bytes;
    census.wrv_vram_bytes = g_runtime_stats.wrv_vram_bytes;
    census.wrv_raw_bytes = g_runtime_stats.raw_bytes;
    census.wrv_ao_denoise_bytes = g_runtime_stats.ao_denoise_bytes;
    census.wrv_sh_pyramid_bytes = g_runtime_stats.sh_pyramid_bytes;
    census.wrv_gi_divisor = g_runtime_stats.gi_divisor;
    census.wrv_ao_divisor = g_runtime_stats.ao_divisor;
    census.wrv_gi_temporal_active = g_runtime_stats.gi_temporal_active;
    census.wrv_ao_temporal_active = g_runtime_stats.ao_temporal_active;
    census.wrv_gi_sh_active = g_runtime_stats.gi_sh_active;
    census.wrv_sky_light_active = g_runtime_stats.sky_light_active;
    census.wrv_sky_captured = g_runtime_stats.sky_captured;
    census.wrv_sky_skip_reason = g_runtime_stats.sky_skip_reason;
    census.wrv_sky_resets = g_runtime_stats.sky_resets;
    census.wrv_refl_active = g_runtime_stats.reflections_active;
    census.wrv_refl_bound = g_runtime_stats.reflections_bound;
    census.wrv_refl_temporal_active = g_runtime_stats.reflections_temporal_active;
    census.wrv_refl_divisor = g_runtime_stats.refl_divisor;
    census.wrv_refl_env_face = g_runtime_stats.refl_env_face;
    census.wrv_refl_env_levels = g_runtime_stats.refl_env_levels;
    census.wrv_refl_bytes = g_runtime_stats.refl_bytes;
    census.wrv_refl_ssr_active = g_runtime_stats.refl_ssr_active;
    census.wrv_refl_ray_count = g_runtime_stats.refl_ray_count;
    census.wrv_scene_call_count = g_runtime_stats.scene_call_count;
    census.wrv_scene_call_width = g_runtime_stats.scene_call_width;
    census.wrv_scene_call_height = g_runtime_stats.scene_call_height;
    census.wrv_scene_call_format = g_runtime_stats.scene_call_format;
    census.wrv_scene_call_accepted = g_runtime_stats.scene_call_accepted;
    census.wrv_scene_copy_mips = g_runtime_stats.scene_copy_mips;
    census.wrv_refl_water_active = g_runtime_stats.reflections_water_active;
    census.wrv_refl_water_bound = g_runtime_stats.reflections_water_bound;
    census.wrv_refl_water_history_valid = g_runtime_stats.refl_water_history_valid;
    census.wrv_refl_water_hook = g_runtime_stats.refl_water_hook;
    census.wrv_refl_water_reason = g_runtime_stats.refl_water_reason;
    census.wrv_water_wave_draws = g_runtime_stats.water_wave_draws;
    census.wrv_water_wave_reason = g_runtime_stats.water_wave_reason;
    census.wrv_refl_cache_on = g_runtime_stats.refl_cache_on;
    census.wrv_refl_cache_entries = g_runtime_stats.refl_cache_entries;
    census.wrv_refl_cache_captured = g_runtime_stats.refl_cache_captured;
    census.wrv_refl_cache_reason = g_runtime_stats.refl_cache_reason;
    census.wrv_refl_cache_bytes = g_runtime_stats.refl_cache_bytes;
    census.wrv_refl_probe_active = g_runtime_stats.refl_probe_active;
    census.wrv_refl_probe_reason = g_runtime_stats.refl_probe_reason;
    census.wrv_refl_probe_resolution = g_runtime_stats.refl_probe_resolution;
    census.wrv_refl_probe_range = g_runtime_stats.refl_probe_range;
    census.wrv_refl_probe_centre = g_runtime_stats.refl_probe_centre;
    census.wrv_refl_probe_state = g_runtime_stats.refl_probe_state;
    census.wrv_refl_probe_generation = g_runtime_stats.refl_probe_generation;
    census.wrv_refl_probe_fill_frames = g_runtime_stats.refl_probe_fill_frames;
    census.wrv_refl_probe_frame_captures = g_runtime_stats.refl_probe_frame_captures;
    census.wrv_refl_probe_frame_deferred = g_runtime_stats.refl_probe_frame_deferred;
    census.wrv_refl_probe_frame_triangles = g_runtime_stats.refl_probe_frame_triangles;
    census.wrv_refl_probe_total_captures = g_runtime_stats.refl_probe_total_captures;
    census.wrv_refl_probe_swaps = g_runtime_stats.refl_probe_swaps;
    census.wrv_refl_probe_bytes = g_runtime_stats.refl_probe_bytes;
    census.wrv_refl_probe_colour = g_runtime_stats.refl_probe_colour;
    census.wrv_refl_probe_colour_reason = g_runtime_stats.refl_probe_colour_reason;
    census.wrv_refl_probe_floor_y = g_runtime_stats.refl_probe_floor_y;
    census.wrv_refl_probe_floor_valid = g_runtime_stats.refl_probe_floor_valid;
    census.wrv_refl_probe_floor_surface_count = g_runtime_stats.refl_probe_floor_surface_count;
    census.wrv_refl_probe_floor_water_count = g_runtime_stats.refl_probe_floor_water_count;
    census.wrv_static_mesh_cache_entries = g_runtime_stats.static_mesh_cache_entries;
    census.wrv_static_mesh_cache_hits = g_runtime_stats.static_mesh_cache_hits;
    census.wrv_static_mesh_cache_replayed_probe = g_runtime_stats.static_mesh_cache_replayed_probe;
    census.wrv_static_mesh_cache_replayed_voxel = g_runtime_stats.static_mesh_cache_replayed_voxel;
    census.wrv_static_mesh_cache_vram_mb = g_runtime_stats.static_mesh_cache_vram_mb;
    census.wrv_instance_cull_detected = g_runtime_stats.instance_cull_detected;
    census.wrv_instance_cull_dispatches = g_runtime_stats.instance_cull_dispatches;
    census.wrv_instance_cull_src_instances = g_runtime_stats.instance_cull_src_instances;
    census.wrv_instance_cull_vram_mb = g_runtime_stats.instance_cull_vram_mb;
    census.wrv_multi_probe_slots = g_runtime_stats.multi_probe_slots;
    census.wrv_multi_probe_active_slots = g_runtime_stats.multi_probe_active_slots;
    census.wrv_multi_probe_remote_active = g_runtime_stats.multi_probe_remote_active;
    census.wrv_multi_probe_remote_centre = g_runtime_stats.multi_probe_remote_centre;
    census.wrv_forward_mode = g_runtime_stats.forward_mode;
    census.wrv_forward_glass_exports = g_runtime_stats.forward_glass_exports;
    census.wrv_forward_opaque_exports = g_runtime_stats.forward_opaque_exports;
    census.wrv_forward_glass_traced = g_runtime_stats.forward_glass_traced;
    census.wrv_forward_char_replayed = g_runtime_stats.forward_char_replayed;
    census.wrv_forward_rtv0_match = g_runtime_stats.forward_rtv0_match;
    census.wrv_forward_dyn_vox_draws = g_runtime_stats.forward_dyn_vox_draws;
    census.wrv_forward_tier2_albedo_hits = g_runtime_stats.forward_tier2_albedo_hits;
    census.wrv_forward_bytes = g_runtime_stats.forward_bytes;
    census.wrv_forward_patched = g_runtime_stats.forward_patched;
    census.wrv_forward_total = g_runtime_stats.forward_total;
    census.wrv_forward_reason = g_runtime_stats.forward_reason;
    census.wrv_forward_glass_reason = g_runtime_stats.forward_glass_reason;
    census.wrv_forward_glass_flush_source = g_runtime_stats.forward_glass_flush_source;
    census.wrv_forward_glass_flush_ps = g_runtime_stats.forward_glass_flush_ps;
    census.wrv_forward_create_calls = g_runtime_stats.forward_create_calls;
    census.wrv_foliage_exclusion = g_runtime_stats.foliage_exclusion;
    census.wrv_foliage_pairs = g_runtime_stats.foliage_pairs;
    census.wrv_foliage_ambiguous = g_runtime_stats.foliage_ambiguous;
    census.wrv_foliage_skipped_camera = g_runtime_stats.foliage_skipped_camera;
    census.wrv_foliage_skipped_shadow = g_runtime_stats.foliage_skipped_shadow;
    census.wrv_ao_isfast = g_runtime_stats.ao_isfast;
    census.wrv_gi_sh_isfast = g_runtime_stats.gi_sh_isfast;
    census.wrv_isfast_noise_bound = g_runtime_stats.isfast_noise_bound;
    census.lamp_check = g_runtime_stats.lamp_check;
    census.wrv_lighting_bind_state = g_runtime_stats.lighting_bind_state;
    census.wrv_lighting_t51_actual = g_runtime_stats.lighting_t51_actual;
    census.wrv_lighting_t51_expected = g_runtime_stats.lighting_t51_expected;
    census.wrv_lighting_t53_actual = g_runtime_stats.lighting_t53_actual;
    census.wrv_lighting_t53_expected = g_runtime_stats.lighting_t53_expected;
    census.wrv_temporal_block = g_runtime_stats.temporal_block;
    census.voxel_octants_frame = g_runtime_stats.voxel_octants_frame;
    census.voxel_octants_clipmap = g_runtime_stats.voxel_octants_clipmap;
    census.wrv_voxel_blend = g_runtime_stats.voxel_blend;
    census.wrv_voxel_blend_typed_load = g_runtime_stats.voxel_blend_typed_load;
    census.wrv_voxel_blend_active = g_runtime_stats.voxel_blend_active;
    census.wrv_inject_key = g_runtime_stats.inject_key;
    census.static_reissue_direct = g_runtime_stats.static_reissue_direct;
    census.static_reissue_indirect = g_runtime_stats.static_reissue_indirect;
    census.static_cache_hits = g_runtime_stats.static_cache_hits;
    census.static_shadow_dedup_hits = g_runtime_stats.static_shadow_dedup_hits;
    census.lamp_cache_active = g_runtime_stats.lamp_cache_active;
    census.lamp_cache_map = g_runtime_stats.lamp_cache_map;
    census.lamp_lit_last16 = g_runtime_stats.lamp_lit_last16;
    census.lamp_record_last16 = g_runtime_stats.lamp_record_last16;
    census.spikes = g_runtime_stats.spikes;
    census.frame_reissue_direct = g_runtime_stats.frame_reissue_direct;
    census.frame_reissue_indirect = g_runtime_stats.frame_reissue_indirect;
    census.frame_cache_hits = g_runtime_stats.frame_cache_hits;
    census.frame_shadow_dedup_hits = g_runtime_stats.frame_shadow_dedup_hits;
    census.frame_reissue_triangles = g_runtime_stats.frame_reissue_triangles;
    census.frame_oversized_reissues = g_runtime_stats.frame_oversized_reissues;
    census.recapture_pending = g_runtime_stats.recapture_pending;
    census.tier_implied_by_debug = g_runtime_stats.tier_implied_by_debug;
    census.backend_reason = g_runtime_stats.backend_reason;
    census.backend_status = g_runtime_stats.backend_status;
    census.capture = g_runtime_stats.capture;
  }
  // Slot 9 is the WRV backend's own state: unsupported game, failed creation or incomplete lighting inputs.
  census.reason_codes[9] = WrvReasonName(census.backend_reason);

  const std::unique_lock lock(g_wrv_snapshot.mutex);
  g_wrv_snapshot.frame = g_render.frame;
  g_wrv_snapshot.version += 1u;
  g_wrv_snapshot.tier = static_cast<WrvTier>(std::min<uint32_t>(runtime_tier, 4u));
  g_wrv_snapshot.ao_mode = static_cast<WrvAoMode>(std::min<uint32_t>(runtime_ao_mode, 2u));
  g_wrv_snapshot.debug_view =
      static_cast<WrvDebugView>(std::min<uint32_t>(runtime_debug_view, static_cast<uint32_t>(WrvDebugView::COUNT) - 1u));
  g_wrv_snapshot.draws_observed = g_render.draws_observed;
  g_wrv_snapshot.lighting_draws = g_render.frame_lighting_draws;
  g_wrv_snapshot.water_ssr_draws = g_render.frame_water_draws;
  g_wrv_snapshot.shadow_draws = g_render.frame_shadow_draws;
  g_wrv_snapshot.gbuffer_draws = g_render.frame_gbuffer_draws;
  g_wrv_snapshot.forward_t17_draws = g_render.frame_forward_draws;
  g_wrv_snapshot.frame_gpu_ms = g_render.total_ms;
  g_wrv_snapshot.census = std::move(census);
}

}  // namespace internal

// utils::pipeline init callback: classifies every vertex and pixel shader once at creation, so ObserveDraw is a
// table lookup instead of a DXBC parse.
inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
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
    const dxbc::Reflection reflection = dxbc::Parse(desc->code, desc->code_size);
    if (!reflection.valid) continue;
    const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(code, desc->code_size);
    if (is_pixel) {
      const contract::ForwardEnvInfo forward = contract::ClassifyForwardEnv(reflection);
      internal::PixelShaderInfo pixel = {.verdict = forward.verdict};
      if (pixel.verdict == contract::ForwardEnvVerdict::ForwardEnv) {
        // Sora writes the G-buffer flag word to o1.w, Kai to o1.z; -1 means the shader computes it.
        const int32_t sora_flag = dxbc::GBufferFlagLiteral(code, desc->code_size);
        const int32_t kai_flag = falcom_extended_shadows::KaiGBufferFlagLiteral(code, desc->code_size);
        pixel.gbuffer_flag = sora_flag >= 0 ? sora_flag : kai_flag;
        pixel.computed_flag = pixel.gbuffer_flag < 0;
      }
      pixel.alpha_tested = contract::ClassifyPixelShader(reflection) == contract::PsClass::AlphaTested;
      const dxbc::ResourceBinding* lights =
          reflection.FindResource(dxbc::kInputStructured, falcom_world::game_lights::kLightingLightsRegister);
      const dxbc::ResourceBinding* light_indices =
          reflection.FindResource(dxbc::kInputStructured, falcom_world::game_lights::kLightingLightIndicesRegister);
      pixel.non_static_caster = lights != nullptr || light_indices != nullptr;
      if (!pixel.non_static_caster
          && (reflection.UsesVariable("chrLightDir_g") || reflection.UsesVariable("chrShadowColor_g")
              || reflection.UsesVariable("chrLightIntensity_g"))) {
        pixel.non_static_caster = true;
      }
      if (!pixel.non_static_caster) {
        // Falcom soft-particle, volumetric cloud, mist, and refraction billboards read
        // depthFadeWidthInv_g / texRefractionDepth and only write SV_Target0, so they are
        // never opaque static G-buffer casters.
        pixel.non_static_caster = reflection.UsesVariable("depthFadeWidthInv_g");
        if (!pixel.non_static_caster) {
          for (const auto& resource : reflection.resources) {
            if (resource.name == "texRefractionDepth") {
              pixel.non_static_caster = true;
              break;
            }
          }
        }
      }
      if (!pixel.non_static_caster) {
        // Sora 1st & Sora 2nd: o1.w literal flags (bit 0 = character, bit 3 == 0 = non-deferred env, bit 6 = glass).
        if (const int32_t sora_flag = dxbc::GBufferFlagLiteral(code, desc->code_size); sora_flag >= 0) {
          const auto bits = static_cast<uint32_t>(sora_flag);
          pixel.non_static_caster = (bits & 1u) != 0u || (bits & 8u) == 0u || (bits & 64u) != 0u;
        }
      }
      if (!pixel.non_static_caster) {
        // Kai: o1.z literal flags (bit 8 = 0x100u = character).
        if (const int32_t kai_flag = falcom_extended_shadows::KaiGBufferFlagLiteral(code, desc->code_size);
            kai_flag >= 0) {
          pixel.non_static_caster = (static_cast<uint32_t>(kai_flag) & 0x100u) != 0u;
        }
      }
      // M3.24p: Kai forward water Pass 1 binds cb_local at b5 and the wave parameters and textures its PS can read, with
      // the forward vertex shader's first six outputs in its input signature.
      pixel.water_wave_compatible =
          reflection.FindResource(dxbc::kInputTexture, 22u) != nullptr
          && reflection.FindResource(dxbc::kInputTexture, 23u) != nullptr
          && reflection.FindResource(dxbc::kInputTexture, 24u) != nullptr
          && reflection.FindResource(dxbc::kInputCBuffer, 5u) != nullptr
          && reflection.UsesVariable("waveFreq_g") && reflection.UsesVariable("waveScale_g")
          && reflection.HasInput("NORMAL", 0u) && reflection.HasInput("TANGENT", 0u)
          && reflection.HasInput("BINORMAL", 0u) && reflection.HasInput("TEXCOORD", 0u)
          && reflection.HasInput("TEXCOORD", 1u);
      pixel.has_tex1 = reflection.FindResource(dxbc::kInputTexture, 1u) != nullptr;
      const std::unique_lock lock(internal::g_shaders.mutex);
      internal::g_shaders.pixel.insert_or_assign(info->pipeline.handle, pixel);
      continue;
    }
    contract::VsClass vs_class = contract::VsClass::NotInstanced;
    if (reflection.FindResource(dxbc::kInputStructured, contract::kInstanceSlot) != nullptr) {
      vs_class = reflection.HasInput("POSITION", 0u) ? contract::ClassifyVertexMotion(reflection)
                                                      : contract::VsClass::NoPosition;
    }
    bool pos_at_o0 = false;
    int32_t texcoord0_reg = -1;
    for (const auto& output : reflection.outputs) {
      if (output.system_value == dxbc::kSystemValuePosition && output.reg == 0u) {
        pos_at_o0 = true;
      } else if (output.semantic == "TEXCOORD" && output.semantic_index == 1u && (output.mask & 0x3u) == 0x3u
                 && output.reg >= 1u && output.reg <= 6u) {
        texcoord0_reg = static_cast<int32_t>(output.reg);
      }
    }
    if (!pos_at_o0) {
      texcoord0_reg = -1;
    }
    internal::VertexShaderInfo vertex = {
        .hash = shader_hash,
        .view = contract::ClassifyVertexView(reflection),
        .vs_class = vs_class,
        .texcoord0_reg = texcoord0_reg,
    };
    if (vertex.view == contract::VsView::Light) {
      for (const auto& resource : reflection.resources) {
        if (resource.type == dxbc::kInputCBuffer && resource.name == "cb_shadow") {
          vertex.shadow_cb_slot = static_cast<int32_t>(resource.bind_point);
        }
      }
      if (const dxbc::ConstantBuffer* shadow_layout = reflection.FindConstantBuffer("cb_shadow", 0u);
          shadow_layout != nullptr && shadow_layout->size <= 80u) {
        for (const auto& variable : shadow_layout->variables) {
          if (variable.name == "shadowViewProj_g" && variable.offset == 0u && variable.size == 64u) {
            vertex.shadow_world_compatible = true;
          }
        }
      }
    } else if (vertex.view == contract::VsView::Camera) {
      for (const auto& resource : reflection.resources) {
        if (resource.type == dxbc::kInputCBuffer && resource.name == contract::kSceneCbName) {
          vertex.scene_cb_slot = static_cast<int32_t>(resource.bind_point);
        }
      }
    }
    const std::unique_lock lock(internal::g_shaders.mutex);
    internal::g_shaders.vertex.insert_or_assign(info->pipeline.handle, vertex);
  }
}

inline void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  (void)device;
  const std::unique_lock lock(internal::g_shaders.mutex);
  internal::g_shaders.vertex.erase(pipeline.handle);
  internal::g_shaders.pixel.erase(pipeline.handle);
}

// Draw / dispatch / present entry points, registered as ReShade events.
inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  internal::ObserveDraw(cmd_list, internal::DrawCall{.count = vertex_count, .instance_count = instance_count,
                                                     .first = first_vertex, .first_instance = first_instance});
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  internal::ObserveDraw(cmd_list, internal::DrawCall{.indexed = true, .count = index_count,
                                                     .instance_count = instance_count, .first = first_index,
                                                     .vertex_offset = static_cast<uint32_t>(vertex_offset),
                                                     .first_instance = first_instance});
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t draw_count,
                                     uint32_t stride) {
  (void)stride;
  if (type == reshade::api::indirect_command::draw) {
    internal::ObserveDraw(cmd_list, internal::DrawCall{
                                       .indirect = true,
                                       .arguments = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle)),  // NOLINT(performance-no-int-to-ptr)
                                       .arguments_offset = static_cast<uint32_t>(offset),
                                       .indirect_draw_count = draw_count,
                                   });
  } else if (type == reshade::api::indirect_command::draw_indexed) {
    internal::ObserveDraw(cmd_list, internal::DrawCall{
                                       .indexed = true,
                                       .indirect = true,
                                       .arguments = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle)),  // NOLINT(performance-no-int-to-ptr)
                                       .arguments_offset = static_cast<uint32_t>(offset),
                                       .indirect_draw_count = draw_count,
                                   });
  } else if (type == reshade::api::indirect_command::dispatch) {
    internal::ObserveDispatch(cmd_list);
  }
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  internal::ObserveDispatch(cmd_list);
  return false;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                      const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  SyncDebugLog();
  if (!g_diag_enabled.load(std::memory_order_relaxed) && EffectiveTier() == 0u) return;
  if (queue == nullptr || swapchain == nullptr) return;
  auto* device = queue->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* immediate = queue->get_immediate_command_list();
  if (immediate == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return;

  // The frame timing poll, the producer poll and the M0 lamp/shadow polls only fill the report; the cb_scene readback is
  // what the WRV image reads back (depth polarity, view-projection, camera and sun), so it always runs. An open frame
  // timing query is closed even after the log is turned off, so its slot comes back.
  const bool diag = g_diag_enabled.load(std::memory_order_relaxed);
  // Not gated: a producer query opened before the log went off must still be closed, or its slot never comes back.
  internal::CloseProducerTiming(context, "present", internal::g_render.lighting_ps_hash);
  if (internal::g_render.frame_timing_open) {
    for (auto& slot : internal::g_render.timing_slots) {
      if (slot.open) {
        internal::QueryTripleEnd(context, &slot);
        internal::g_render.frame_timing_open = false;
        break;
      }
    }
  }
  if (diag || profiler::Measuring()) {
    for (auto& slot : internal::g_render.timing_slots) {
      const double milliseconds = internal::QueryTriplePoll(context, &slot);
      if (milliseconds >= 0.0) {
        internal::g_render.total_ms =
            (internal::g_render.total_ms <= 0.f
                 ? static_cast<float>(milliseconds)
                 : internal::g_render.total_ms * 0.9f + static_cast<float>(milliseconds) * 0.1f);
      }
    }
  }
  if (diag) {
    double producer_ms = -1.0;
    for (auto& slot : internal::g_render.producer_timings) {
      const double measured = internal::QueryTriplePoll(context, &slot);
      if (measured < 0.0) continue;
      producer_ms = measured;
      internal::g_render.producer_samples += 1u;
      internal::g_render.producer_ms_ema = internal::g_render.producer_samples == 1u
          ? static_cast<float>(measured)
          : internal::g_render.producer_ms_ema * 0.9f + static_cast<float>(measured) * 0.1f;
    }
    if (producer_ms >= 0.0) {
      internal::g_render.kai_ssgi_producer_gpu_ms = internal::g_render.producer_ms_ema;
    }
  }

  internal::PollConstantBufferReadback(context);
  if (diag) {
    internal::PollLampReadback(context);
    internal::PollShadowSamples(context);
  }

  const auto back_buffer = swapchain->get_current_back_buffer();
  const auto desc = device->get_resource_desc(back_buffer);
  if (desc.type == reshade::api::resource_type::texture_2d) {
    internal::g_render.swapchain_w = desc.texture.width;
    internal::g_render.swapchain_h = desc.texture.height;
    internal::g_render.swapchain_fmt = static_cast<uint32_t>(desc.texture.format);
  }
  internal::ReadAdapterDescription(device);
  if (!internal::g_render.present_seen) {
    internal::g_render.present_seen = true;
    g_log_ring.Push(internal::g_render.frame, "present",
                    std::format("adapter='{}' swapchain={}x{} fmt={}", internal::g_render.adapter_desc,
                                internal::g_render.swapchain_w, internal::g_render.swapchain_h,
                                internal::g_render.swapchain_fmt));
  }

  internal::PublishSnapshot();

  // Frame rollover: the next frame's counters start empty.
  internal::g_render.shadow_keys.clear();
  internal::g_render.gbuffer_keys.clear();
  internal::g_render.frame_forward_shaders.clear();
  internal::g_render.frame_glass_rt0.clear();
  internal::g_render.frame_shadow_groups.clear();
  internal::g_render.frame_shadow_sample_keys.clear();
  internal::g_render.frame_lighting_draws = 0u;
  internal::g_render.frame_water_draws = 0u;
  internal::g_render.frame_shadow_draws = 0u;
  internal::g_render.frame_shadow_indirect_draws = 0u;
  internal::g_render.frame_gbuffer_draws = 0u;
  internal::g_render.frame_gbuffer_indirect_draws = 0u;
  internal::g_render.frame_forward_draws = 0u;
  internal::g_render.frame_glass_draws = 0u;
  internal::g_render.frame_opaque_draws = 0u;
  internal::g_render.frame_pre_water_glass = 0u;
  internal::g_render.frame_post_water_glass = 0u;
  internal::g_render.frame_max_rtvs = 0u;
  internal::g_render.frame_rt0_fmt = 0u;
  internal::g_render.frame_producer_draws = 0u;
  internal::g_render.frame_producer_rtv_count = 0u;
  internal::g_render.frame_producer_before_lighting = false;
  internal::g_render.frame += 1u;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  for (auto& slot : internal::g_render.timing_slots) {
    if (slot.disjoint != nullptr) slot.disjoint->Release();
    if (slot.begin != nullptr) slot.begin->Release();
    if (slot.end != nullptr) slot.end->Release();
    slot = {};
  }
  for (auto& slot : internal::g_render.producer_timings) {
    if (slot.disjoint != nullptr) slot.disjoint->Release();
    if (slot.begin != nullptr) slot.begin->Release();
    if (slot.end != nullptr) slot.end->Release();
    slot = {};
  }
  for (auto& sample : internal::g_render.shadow_samples) {
    if (sample.slot.buffer != nullptr) sample.slot.buffer->Release();
    sample = {};
  }
  for (auto* slot : {&internal::g_render.cb_staging, &internal::g_render.lamps_staging}) {
    if (slot->buffer != nullptr) slot->buffer->Release();
    *slot = {};
  }
  internal::g_render.frame_timing_open = false;
  internal::g_render.shadow_octant_mask = 0u;
  internal::g_render.shadow_octant_frame = 0u;
  internal::g_render.shadow_dsv_logged.clear();
  internal::g_render.shadow_dsv_width = 0u;
  internal::g_render.shadow_dsv_height = 0u;
  internal::g_render.shadow_dsv_array_size = 0u;
  internal::g_render.shadow_tex_array_size = 0u;
  {
    const std::unique_lock lock(internal::g_shaders.mutex);
    internal::g_shaders.vertex.clear();
    internal::g_shaders.pixel.clear();
  }
}

// Shared clipboard write for the full report and the profiler block: UTF-8 to CF_UNICODETEXT, then the same
// "copied N chars" feedback and log line. Callers pass the tag used in the log ring.
inline void CopyTextToClipboard(const std::string& text, const char* tag) {
  const int wide_length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  bool copied = false;
  if (wide_length > 0 && OpenClipboard(nullptr) != FALSE) {
    EmptyClipboard();
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (static_cast<size_t>(wide_length) + 1u) * sizeof(wchar_t));
    auto* wide = (memory != nullptr ? static_cast<wchar_t*>(GlobalLock(memory)) : nullptr);
    if (wide != nullptr) {
      MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide, wide_length);
      wide[wide_length] = L'\0';
      GlobalUnlock(memory);
      copied = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    }
    if (!copied && memory != nullptr) {
      GlobalFree(memory);
    }
    CloseClipboard();
  }
  if (copied) {
    g_copy_feedback_tick.store(GetTickCount64(), std::memory_order_relaxed);
    g_copy_feedback_chars.store(static_cast<uint32_t>(text.size()), std::memory_order_relaxed);
    g_log_ring.Push(internal::g_render.frame, tag, std::format("copied {} characters", text.size()));
  } else {
    g_log_ring.Push(internal::g_render.frame, tag, "clipboard copy failed");
  }
}

// Copies the published snapshot and the log ring to the Windows clipboard. The
// caller is the overlay draw thread; no D3D11 call and no lock is held here
// after the local text is built.
inline void CopyReportToClipboard(const char* game) {
  std::string text = std::format("Falcom Engine+ WRV M0 report\ngame={} tick={}\n", game != nullptr ? game : "unknown",
                                 GetTickCount64());
  {
    const std::shared_lock lock(g_wrv_snapshot.mutex);
    const WrvDiagSnapshot& snapshot = g_wrv_snapshot;
    const WrvM0Census& census = snapshot.census;
    text += std::format("[build]\n  addon={}\n  game={}\n  debug_log={}\n", census.addon_build_stamp,
                        census.game_name.empty() ? (game != nullptr ? game : "unknown") : census.game_name,
                        g_debug_log_enabled >= 0.5f ? "on" : "off");
    text += std::format("[device]\n  api={} adapter='{}' swapchain={}x{} fmt={}\n  depth={}x{} fmt={} inverted={}\n",
                        census.device_api, census.adapter_desc, census.swapchain_w, census.swapchain_h,
                        census.swapchain_fmt, census.depth_w, census.depth_h, census.depth_fmt, census.depth_inverted);
    const falcom_frame_queue::Status frame_queue = falcom_frame_queue::GetStatus();
    const std::string frame_queue_state =
        frame_queue.mode == falcom_frame_queue::Mode::Failed
            ? std::format("failed(0x{:08X})", static_cast<uint32_t>(frame_queue.result))
            : std::string(falcom_frame_queue::ModeName(frame_queue.mode));
    text += std::format("  frame_queue={} game={} state={}\n", frame_queue.current, frame_queue.game,
                        frame_queue_state);
    text += std::format("[wrv_state]\n  frame={} tier={} ao_mode={} debug_view={} draws_observed={}\n"
                        "  resolution_scaling_g={:.4f},{:.4f}\n",
                        snapshot.frame,
                        snapshot.tier == WrvTier::Off ? "off" : (snapshot.tier == WrvTier::Low ? "low"
                            : (snapshot.tier == WrvTier::Mid ? "mid"
                            : (snapshot.tier == WrvTier::High ? "high" : "custom"))),
                        snapshot.ao_mode == WrvAoMode::Off ? "off" : (snapshot.ao_mode == WrvAoMode::HybridMacro
                            ? "hybrid_macro" : "unified"),
                        static_cast<uint32_t>(snapshot.debug_view), snapshot.draws_observed,
                        census.resolution_scaling_g, census.resolution_scaling_g_y);
    if (census.wrv_cascade_count != 0u) {
      std::string voxel_sizes;
      std::string coverage;
      for (uint32_t cascade = 0u; cascade < census.wrv_cascade_count; ++cascade) {
        if (cascade != 0u) {
          voxel_sizes += '/';
          coverage += '/';
        }
        voxel_sizes += std::format("{:.2f}", census.wrv_voxel_size[cascade]);
        coverage += std::format("{:.1f}x{:.1f}x{:.1f}", census.wrv_grid[0] * census.wrv_voxel_size[cascade],
                                census.wrv_grid[1] * census.wrv_voxel_size[cascade],
                                census.wrv_grid[2] * census.wrv_voxel_size[cascade]);
      }
      text += std::format("[wrv_volume]\n  count={} grid={}x{}x{} voxel_m={} coverage_m={} gi_reach={:.1f}m "
                          "lamp_reach={:.1f}m volume={:.1f}MB\n",
                          census.wrv_cascade_count, census.wrv_grid[0], census.wrv_grid[1], census.wrv_grid[2],
                          voxel_sizes, coverage, census.wrv_max_reach_m, census.wrv_lamp_reach_m,
                          static_cast<double>(census.wrv_volume_bytes) / (1024.0 * 1024.0));
    }
    // M2.10: the profiler block is the one timings source; the Debug Log report appends the same text its Copy Report
    // produces, so both paths read one average per row. It prints "unavailable" only when both measuring switches are off.
    const std::string profiler_game =
        census.game_name.empty() ? (game != nullptr ? game : "unknown") : census.game_name;
    text += profiler::BuildReportText(profiler_game.c_str());
    text += std::format("[counts]\n  lighting_draws={} water_ssr_draws={} shadow_draws={} gbuffer_draws={} "
                        "forward_t17_draws={}\n",
                        snapshot.lighting_draws, snapshot.water_ssr_draws, snapshot.shadow_draws, snapshot.gbuffer_draws,
                        snapshot.forward_t17_draws);
    text += std::format("[wrv_m1]\n  status={} implied_mid={} recapture_pending={}\n"
                        "  voxel_blend={:.2f} typed_load={} variant={} inject_key={}\n"
                        "  internal_res={}x{} vram_mb={:.2f}\n"
                        "  voxel_octants_frame=0x{:02X} voxel_octants_clipmap=0x{:02X}\n"
                        "  static_reissue_direct={} static_reissue_indirect={} static_cache_hits={} "
                        "static_shadow_dedup_hits={}\n"
                        "  frame_reissue_direct={} frame_reissue_indirect={} frame_reissue_tris={} frame_cache_hits={} "
                        "frame_shadow_dedup={} frame_oversized={}\n"
                        "  lamp_cache_active={} lamp_cache_map={}\n"
                        "  foliage_pairs={} foliage_ambiguous={} foliage_skipped_camera={} "
                        "foliage_skipped_shadow={}\n",
                        census.backend_status, census.tier_implied_by_debug ? 1u : 0u,
                        census.recapture_pending ? 1u : 0u,
                        census.wrv_voxel_blend, census.wrv_voxel_blend_typed_load ? "yes" : "no",
                        census.wrv_voxel_blend_active ? "blend" : "direct",
                        census.wrv_inject_key ? "yes" : "no",
                        census.internal_depth_w, census.internal_depth_h,
                        static_cast<double>(census.wrv_vram_bytes) / (1024.0 * 1024.0), census.voxel_octants_frame,
                        census.voxel_octants_clipmap, census.static_reissue_direct, census.static_reissue_indirect,
                        census.static_cache_hits, census.static_shadow_dedup_hits, census.frame_reissue_direct,
                        census.frame_reissue_indirect, census.frame_reissue_triangles, census.frame_cache_hits,
                        census.frame_shadow_dedup_hits, census.frame_oversized_reissues, census.lamp_cache_active,
                        census.lamp_cache_map, census.wrv_foliage_pairs, census.wrv_foliage_ambiguous,
                        census.wrv_foliage_skipped_camera, census.wrv_foliage_skipped_shadow);
    text += std::format("  capture={} view={}/{} enqueued={} saved={} failed={} error={}\n",
                        census.capture.phase, census.capture.view_index,
                        static_cast<uint32_t>(WrvDebugView::COUNT), census.capture.enqueued, census.capture.saved,
                        census.capture.failed,
                        census.capture.error.empty() ? "none" : census.capture.error.c_str());
    // M2.4 lamp diagnostic: both rings left to right, oldest poll first. A lit count that swings while the camera stands
    // still shows here next to the record count the poll parsed.
    std::string lamp_lit_last16;
    std::string lamp_records_last16;
    for (uint32_t index = 0u; index < census.lamp_lit_last16.size(); ++index) {
      lamp_lit_last16 += std::format("{}{}", index == 0u ? "" : ",", census.lamp_lit_last16[index]);
      lamp_records_last16 += std::format("{}{}", index == 0u ? "" : ",", census.lamp_record_last16[index]);
    }
    text += std::format("  lamp_lit_last16={} lamp_records_last16={}\n", lamp_lit_last16, lamp_records_last16);
    const char* gi_res = census.wrv_gi_divisor == 2u ? "1/2"
        : (census.wrv_gi_divisor == 4u ? "1/4"
        : (census.wrv_gi_divisor == 8u ? "1/8" : "1/16"));
    text += std::format("[wrv_m2]\n  ao_mode={} gi_enabled={} gi_quality={} ao_quality={} ao_radius={:.2f} "
                        "ao_detail={:.2f} ao_detail_radius={:.2f}\n"
                        "  gi_res={} ao_res={} gi_temporal={} gi_temporal_active={} ao_temporal_active={} "
                        "foliage_excl={}\n"
                        "  gi_intensity={:.2f} probe_replace={:.2f} fill={} fill_strength={:.2f} fill_replace={:.2f} "
                        "char_gi={:.2f} char_ambient={} char_ambient_strength={:.2f} ao_strength={:.2f} "
                        "ao_sky_weight={:.2f}\n"
                        "  char_ao={} char_macro={} char_macro_strength={:.2f} char_micro={} "
                        "char_micro_strength={:.2f}\n"
                        "  gi_history={:.2f} gi_hist_len={:.0f} gi_reject={:.2f}/{:.2f}\n"
                        "  ao_svgf_history={:.2f} ao_iterations={:.0f} ao_depth_sigma={:.2f} ao_normal_power={:.0f} "
                        "ao_hist_len={:.0f} ao_reject={:.2f}/{:.2f}\n"
                        "  ao_foliage_value={:.2f} gi_aperture={:.2f} ao_aperture={:.2f} ao_falloff={:.2f} "
                        "ao_isfast={} gi_sh_isfast={} noise={}\n"
                        "  gi_sh_packing={} gi_downsample={} gi_npow={:.1f} gi_deps={:.5f} gi_dering={:.2f} "
                        "gi_calib={}\n"
                        "  raw_mb={:.2f} ao_denoise_mb={:.2f} sh_mb={:.2f} vram_mb={:.2f}\n"
                        "  lighting_bind={} t51={}/{} t53={}/{} temporal_block={}\n",
                        g_ao_mode < 0.5f ? "off" : (g_ao_mode < 1.5f ? "hybrid_macro" : "unified"),
                        g_gi_enabled >= 0.5f ? 1u : 0u,
                        static_cast<int>(std::lround(RequestedQuality(g_gi_quality))),
                        static_cast<int>(std::lround(RequestedQuality(g_ao_quality))), g_ao_radius,
                        g_ao_detail, g_ao_detail_radius,
                        gi_res,
                        census.wrv_ao_divisor == 1u ? "full" : "half",
                        g_gi_temporal >= 0.5f ? 1u : 0u,
                        census.wrv_gi_temporal_active ? 1u : 0u,
                        census.wrv_ao_temporal_active ? 1u : 0u, census.wrv_foliage_exclusion ? 1u : 0u,
                        g_gi_intensity, g_probe_replace, g_shadow_fill >= 0.5f ? "on" : "off",
                        g_shadow_fill_strength, g_shadow_fill_replace, g_char_gi_strength,
                        g_char_ambient_replace >= 0.5f ? "on" : "off", g_char_ambient_replace_strength, g_ao_strength,
                        g_ao_sky_weight,
                        g_char_ao >= 0.5f ? "on" : "off", g_char_macro_ao >= 0.5f ? "on" : "off",
                        g_char_macro_ao_strength, g_char_micro_ao >= 0.5f ? "on" : "off",
                        g_char_micro_ao_strength,
                        g_gi_svgf_history, g_gi_svgf_history_length, g_gi_svgf_depth_reject, g_gi_svgf_normal_reject,
                        g_ao_svgf_history, g_ao_svgf_iterations, g_ao_denoise_depth_sigma, g_ao_denoise_normal_power,
                        g_ao_denoise_history_length, g_ao_denoise_depth_reject, g_ao_denoise_normal_reject,
                        g_ao_foliage_value, g_gi_cone_aperture_scale, g_ao_cone_aperture_scale, g_ao_falloff_power,
                        g_ao_isfast >= 0.5f ? 1u : 0u, g_gi_sh_isfast >= 0.5f ? 1u : 0u,
                        census.wrv_isfast_noise_bound ? "bound" : "missing",
                        g_gi_sh_packing >= 0.5f ? "luma_l1" : "color_l1",
                        static_cast<int>(std::lround(std::clamp(g_gi_downsample_mode, 0.f, 2.f))),
                        g_gi_upscale_normal_power, g_gi_upscale_depth_epsilon, g_gi_sh_deringing,
                        g_gi_sh_calibration >= 0.5f ? "paper_raw" : "irradiance",
                        static_cast<double>(census.wrv_raw_bytes) / (1024.0 * 1024.0),
                        static_cast<double>(census.wrv_ao_denoise_bytes) / (1024.0 * 1024.0),
                        static_cast<double>(census.wrv_sh_pyramid_bytes) / (1024.0 * 1024.0),
                        static_cast<double>(census.wrv_vram_bytes) / (1024.0 * 1024.0),
                        census.wrv_lighting_bind_state == 1u ? "ok"
                            : (census.wrv_lighting_bind_state == 2u ? "MISMATCH" : "none"),
                        census.wrv_lighting_t51_actual, census.wrv_lighting_t51_expected,
                        census.wrv_lighting_t53_actual, census.wrv_lighting_t53_expected,
                        census.wrv_temporal_block == 1u ? "no_motion"
                            : (census.wrv_temporal_block == 2u ? "guard"
                            : (census.wrv_temporal_block == 3u ? "no_frame" : "none")));
    // M2.8b sky lighting: the capture runs at the tonemap, so the skip reason names the exact missing input on a frame
    // that did not capture, and sky_resets counts every clear (allocation, feature off, loading gap).
    text += std::format("[wrv_sky]\n  light={} captured={} reason={} strength={:.2f} saturation={:.2f} replace={:.2f} "
                        "fallback={} fallback_strength={:.2f} occlusion={:.2f} resets={}\n",
                        census.wrv_sky_light_active ? "on" : "off", census.wrv_sky_captured ? "yes" : "no",
                        census.wrv_sky_skip_reason.c_str(), g_sky_light_strength, g_sky_light_saturation,
                        g_sky_light_replace, g_sky_fallback >= 0.5f ? "on" : "off", g_sky_fallback_strength,
                        g_sky_occlusion, census.wrv_sky_resets);
    // M3.1 reflections: the environment cube shape the Falcom angle is built from, the trace resolution actually
    // allocated, and the settings the guide, trace and resolve consumed.
    const char* refl_trace =
        census.wrv_refl_divisor == 1u ? "full" : (census.wrv_refl_divisor == 2u ? "half" : "quarter");
    const char* refl_miss = g_refl_miss_fallback < 0.5f ? "sky+env"
        : (g_refl_miss_fallback < 1.5f ? "env" : (g_refl_miss_fallback < 2.5f ? "sky" : "black"));
    const char* refl_ssr_source = g_refl_ssr_colour_source < 0.5f ? "prev" : "radiance";
    const char* refl_ssr_ray = g_refl_ssr_ray_mode < 0.5f ? "mirror" : "random";
    const char* refl_ssr_occluded = g_refl_ssr_occluded_hits < 0.5f ? "reject" : "continue";
    const char* refl_denoiser = g_refl_denoiser < 0.5f ? "simple" : (g_refl_denoiser < 1.5f ? "dnsr" : "off");
    const char* refl_water_roughness =
        g_refl_water_roughness < 0.5f ? "mirror" : (g_refl_water_roughness < 1.5f ? "game" : "custom");
    const char* refl_water_occluded_fill = g_refl_water_occluded_fill < 0.5f ? "off"
        : (g_refl_water_occluded_fill < 1.5f ? "neighbour" : "game");
    const char* refl_water_colour = g_refl_water_colour_source < 0.5f ? "scene" : "game";
    const char* refl_water_edge_fade = g_refl_water_edge_fade < 0.5f ? "off" : "on";
    const char* refl_water_insert = g_refl_water_insert < 0.5f ? "direct" : "game";
    const int refl_spatial_radius = std::clamp<int>(static_cast<int>(std::lround(g_refl_spatial_radius)), 0, 3);
    text += std::format("[wrv_reflections]\n  on={} bound={} temporal={} trace={} env_face={} env_levels={} "
                        "vram_mb={:.2f}\n"
                        "  roughness={:.2f}/{:.2f} threshold={:.3f} fallback={:.2f}/{:.2f} apply={}/{}/{} miss={} "
                        "miss_strength={:.2f} intensity={:.2f}\n"
                        "  temporal_strength={:.2f} clamp={:.2f} mirror_sharpness={:.2f}\n"
                        "  ssr={} source={} ray={} rays={} max_intersections={:.0f} detailed_mip={} thickness={:.2f}"
                        " occluded={} max_length={:.0f} rays_per_quad={} roughness={:.2f}/{:.2f} "
                        "edge={:.2f} "
                        "grazing={:.2f}-{:.2f} strength={:.2f} blur={:.2f}\n"
                        "  denoiser={} reprojection={} spatial_radius={} blur={} variance_guided={} "
                        "variance_threshold={:.4f}\n"
                        "  water={} apply={} bound={} hook={} reason={} intensity={:.2f} roughness={} value={:.3f} "
                        "confidence={:.2f} occluded_fill={} temporal={:.2f} history={} colour={} edge_fade={} "
                        "insert={} waves={:.2f}/{}/{} feather={:.1f}\n"
                        "  cache={} entries={} captured={} reason={} vram_mb={:.2f}\n",
                        census.wrv_refl_active ? "on" : "off", census.wrv_refl_bound ? "yes" : "no",
                        census.wrv_refl_temporal_active ? "yes" : "no", refl_trace, census.wrv_refl_env_face,
                        census.wrv_refl_env_levels, static_cast<double>(census.wrv_refl_bytes) / (1024.0 * 1024.0),
                        g_refl_roughness_scale, g_refl_roughness_curve, g_refl_mirror_threshold,
                        g_refl_fallback_start, g_refl_fallback_width,
                        g_refl_apply_surfaces >= 0.5f ? 1 : 0, g_refl_apply_crystal >= 0.5f ? 1 : 0,
                        g_refl_apply_planar >= 0.5f ? 1 : 0, refl_miss, g_refl_miss_strength, g_refl_intensity,
                        g_refl_temporal_strength, g_refl_temporal_clamp, g_refl_mirror_sharpness,
                        census.wrv_refl_ssr_active ? "on" : "off", refl_ssr_source, refl_ssr_ray,
                        census.wrv_refl_ray_count,
                        g_refl_ssr_max_intersections, g_refl_ssr_most_detailed_mip, g_refl_ssr_depth_thickness,
                        refl_ssr_occluded,
                        g_refl_ssr_max_ray_length, 1 << static_cast<int>(g_refl_ssr_rays_per_quad),
                        g_refl_ssr_roughness_cutoff, g_refl_ssr_roughness_fade, g_refl_ssr_edge_fade,
                        g_refl_ssr_grazing_start, g_refl_ssr_grazing_end, g_refl_ssr_confidence_strength,
                        g_refl_ssr_roughness_blur,
                        refl_denoiser, g_refl_hit_reprojection >= 0.5f ? "hit" : "motion", refl_spatial_radius,
                        g_refl_blur_pass >= 0.5f ? "on" : "off", g_refl_ssr_variance_guided >= 0.5f ? "on" : "off",
                        g_refl_ssr_variance_threshold,
                        census.wrv_refl_water_active ? "on" : "off", g_refl_apply_water >= 0.5f ? 1 : 0,
                        census.wrv_refl_water_bound ? "yes" : "no", census.wrv_refl_water_hook.c_str(),
                        census.wrv_refl_water_reason.c_str(), g_refl_water_intensity, refl_water_roughness,
                        g_refl_water_roughness_value, g_refl_water_confidence, refl_water_occluded_fill,
                        g_refl_water_temporal, census.wrv_refl_water_history_valid ? "valid" : "reset",
                        refl_water_colour, refl_water_edge_fade, refl_water_insert, g_refl_water_wave_strength,
                        census.wrv_water_wave_draws, census.wrv_water_wave_reason.c_str(),
                        g_refl_water_edge_feather,
                        census.wrv_refl_cache_on ? "on" : "off", census.wrv_refl_cache_entries,
                        census.wrv_refl_cache_captured ? "yes" : "no", census.wrv_refl_cache_reason.c_str(),
                        static_cast<double>(census.wrv_refl_cache_bytes) / (1024.0 * 1024.0));
    // M3.22: the reflection probe's shape, front centre and fill state, with the capture counters of the last frame.
    // M3.23 adds the trace's step count and base thickness; M3.23b the colour cube and its write; M3.24a the probe colour
    // mip chain's blur scale; M3.24g the thick-hit hole fill; M3.24h the anchor height and measured reflecting floor.
    const std::string probe_floor = census.wrv_refl_probe_floor_valid
        ? std::format("{:.2f}", census.wrv_refl_probe_floor_y)
        : std::string("none");
    text += std::format("  probe={} reason={} res={} range={:.1f} centre=({:.2f},{:.2f},{:.2f}) state={} gen={} "
                        "fill_frames={} frame_captures={} frame_deferred={} frame_tris={} total_captures={} swaps={} "
                        "steps={:.0f} thickness={:.2f} colour={} colour_reason={} blur={:.2f} hole_fill={} height={:.2f} "
                        "floor={} floor_slots={}/{} multi={}/{} remote={} vram_mb={:.2f}\n",
                        census.wrv_refl_probe_active ? "on" : "off", census.wrv_refl_probe_reason.c_str(),
                        census.wrv_refl_probe_resolution, census.wrv_refl_probe_range,
                        census.wrv_refl_probe_centre[0], census.wrv_refl_probe_centre[1],
                        census.wrv_refl_probe_centre[2], census.wrv_refl_probe_state.c_str(),
                        census.wrv_refl_probe_generation, census.wrv_refl_probe_fill_frames,
                        census.wrv_refl_probe_frame_captures, census.wrv_refl_probe_frame_deferred,
                        census.wrv_refl_probe_frame_triangles, census.wrv_refl_probe_total_captures,
                        census.wrv_refl_probe_swaps, g_refl_probe_steps, g_refl_probe_thickness,
                        census.wrv_refl_probe_colour ? "on" : "off", census.wrv_refl_probe_colour_reason.c_str(),
                        g_refl_probe_blur, g_refl_probe_hole_fill >= 0.5f ? "on" : "off", g_refl_probe_height,
                        probe_floor, census.wrv_refl_probe_floor_surface_count, census.wrv_refl_probe_floor_water_count,
                        census.wrv_multi_probe_slots, census.wrv_multi_probe_active_slots,
                        census.wrv_multi_probe_remote_active ? "on" : "off",
                        static_cast<double>(census.wrv_refl_probe_bytes) / (1024.0 * 1024.0));
    text += std::format("[wrv_static_cache]\n  on={} entries={} hits={} replayed_probe={} replayed_voxel={} "
                        "vram_mb={}\n",
                        g_wrv_static_mesh_cache >= 0.5f ? "on" : "off", census.wrv_static_mesh_cache_entries,
                        census.wrv_static_mesh_cache_hits, census.wrv_static_mesh_cache_replayed_probe,
                        census.wrv_static_mesh_cache_replayed_voxel, census.wrv_static_mesh_cache_vram_mb);
    text += std::format("[wrv_instance_cull]\n  on={} detected={} dispatches={} src_instances={} vram_mb={}\n",
                        g_wrv_unculled_instance_capture >= 0.5f ? "on" : "off", census.wrv_instance_cull_detected,
                        census.wrv_instance_cull_dispatches, census.wrv_instance_cull_src_instances,
                        census.wrv_instance_cull_vram_mb);
    // M3.5: what the DynCube auto-skip leaves out while WRV owns both deferred cube classes, and the consumers that keep
    // the cube chain running.
    text += std::format("  dyncube: skipped for {} / still running for {}\n",
                        DynCubeSitesOwned() ? "surfaces+crystal (DynCube flags and SSR pass)" : "nothing",
                        "forward t17, capture/filter, water composite");
    // M3.8: every tonemap draw's t0 in the last presented frame and which call the shared scene gate accepted.
    std::string scene_copy;
    for (uint32_t index = 0u; index < census.wrv_scene_call_count; ++index) {
      scene_copy += std::format("{}{}x{}/{}/{}", index == 0u ? "" : ",", census.wrv_scene_call_width[index],
                                census.wrv_scene_call_height[index], census.wrv_scene_call_format[index],
                                census.wrv_scene_call_accepted[index] ? "accepted" : "skipped");
    }
    text += std::format("  scene_copy calls={} t0={} mips={}\n", census.wrv_scene_call_count,
                        scene_copy.empty() ? "none" : scene_copy.c_str(), census.wrv_scene_copy_mips);
    const char* forward_mode = "off";
    switch (census.wrv_forward_mode) {
      case 1u: forward_mode = "glass"; break;
      case 2u: forward_mode = "characters"; break;
      case 3u: forward_mode = "glass+characters"; break;
      default: break;
    }
    text += std::format("[wrv_forward]\n  mode={} glass_exports={} opaque_exports={} glass_traced={} "
                        "char_replayed={} rtv0_t0={} dyn_vox_draws={} tier2_albedo_hits={} vram_mb={:.2f} patched={}/{} "
                        "reason={} glass_reason={} cb={} flush={}({:#010X})\n",
                        forward_mode, census.wrv_forward_glass_exports, census.wrv_forward_opaque_exports,
                        census.wrv_forward_glass_traced, census.wrv_forward_char_replayed,
                        census.wrv_forward_rtv0_match ? "yes" : "no", census.wrv_forward_dyn_vox_draws,
                        census.wrv_forward_tier2_albedo_hits,
                        static_cast<double>(census.wrv_forward_bytes) / (1024.0 * 1024.0),
                        census.wrv_forward_patched, census.wrv_forward_total,
                        census.wrv_forward_reason.c_str(), census.wrv_forward_glass_reason.c_str(),
                        census.wrv_forward_create_calls,
                        census.wrv_forward_glass_flush_source != nullptr ? census.wrv_forward_glass_flush_source
                                                                         : "none",
                        census.wrv_forward_glass_flush_ps);
    text += std::format("[m0_census]\n  lighting_ps=0x{:08X} water_ssr_ps=0x{:08X} free_srv_t51_53_mask={}\n"
                        "  kai_ssgi_t9=0x{:X} producer=0x{:08X} producer_ms={:.3f}\n"
                        "  shadow_draws={} gbuffer_draws={} vb_ib_overlap={:.3f} shadow_octants=0x{:02X}\n"
                        "  shadow_octants_sample_frame={} sun_octants=0x{:02X} lamp_octants=0x{:02X}\n"
                        "  shadow_indirect={} gbuffer_indirect={} shadow_dsv={}x{}x{} view_array={} tex_array={} groups={}\n"
                        "  lamps={} off_frustum={} behind_cam={}\n"
                        "  fwd_t17_glass={} fwd_t17_opaque={} glass_passes={} rt0_fmt={} max_rtvs={} "
                        "o1w_shaders={}\n"
                        "  pre_water_glass={} post_water_glass={} glass_rt0_variants={}\n"
                        "  kai_ssgi_producer_draws={} producer_rtv_count={} producer_before_lighting={} "
                        "producer_samples={}\n"
                        "  kai_ssgi_producer_closed_by={} close_ps=0x{:08X} t9={}x{} fmt={}\n",
                        census.lighting_ps_hash, census.water_ssr_ps_hash, census.free_srv_slots_verified,
                        census.kai_ssgi_t9_res_handle, census.kai_ssgi_producer_hash, census.kai_ssgi_producer_gpu_ms,
                        census.shadow_draw_count, census.gbuffer_draw_count, census.vb_ib_overlap_ratio,
                        census.shadow_azimuth_coverage_8octants, census.shadow_octants_sample_frame,
                        census.sun_azimuth_mask, census.lamp_azimuth_mask, census.shadow_indirect_draws,
                        census.gbuffer_indirect_draws, census.shadow_dsv_width, census.shadow_dsv_height,
                        census.shadow_dsv_array_size, census.shadow_dsv_array_size, census.shadow_tex_array_size,
                        census.shadow_dsv_groups,
                        census.lamp_total_count,
                        census.lamp_off_frustum_count, census.lamps_behind_cam, census.fwd_t17_glass_draws,
                        census.fwd_t17_opaque_draws, census.fwd_t17_glass_pass_count, census.fwd_t17_rt0_fmt,
                        census.fwd_t17_max_rtvs, census.fwd_t17_computed_o1w_shaders, census.pre_water_glass_draws,
                        census.post_water_glass_draws, census.fwd_t17_glass_rt0_variants,
                        census.kai_ssgi_producer_draws, census.kai_ssgi_producer_rtv_count,
                        census.kai_ssgi_producer_before_lighting, census.kai_ssgi_producer_samples,
                        census.kai_ssgi_producer_close != nullptr ? census.kai_ssgi_producer_close : "none",
                        census.kai_ssgi_producer_close_hash, census.kai_ssgi_t9_width, census.kai_ssgi_t9_height,
                        census.kai_ssgi_t9_format);
    // M2.4 spike recorder: the flagged present intervals against the average they were measured against, the last 32
    // present intervals (oldest first), and where that frame's WRV CPU time went. Observation is only timed with the log
    // on, so it reads 0 in an off report.
    std::string recent_ms;
    for (uint32_t index = 0u; index < census.spikes.recent_count && index < census.spikes.recent_ms.size(); ++index) {
      recent_ms += std::format("{}{:.1f}", index == 0u ? "" : ",", census.spikes.recent_ms[index]);
    }
    text += std::format("[wrv_spikes]\n  average_ms={:.3f} spikes={} spikes_cpu_over_2ms={} logged={}\n  recent_ms={}\n",
                        census.spikes.average_ms, census.spikes.spike_count, census.spikes.spike_cpu_over_2ms,
                        census.spikes.count, recent_ms);
    for (uint32_t index = 0u; index < census.spikes.count && index < census.spikes.frames.size(); ++index) {
      const WrvSpikeFrame& frame = census.spikes.frames[index];
      text += std::format(
          "  frame={} interval_ms={:.3f} average_ms={:.3f} observe_us={:.0f} reissue_us={:.0f} lighting_us={:.0f} "
          "present_us={:.0f} lamp_poll_us={:.0f} reissue={}/{}/{} wave={} origin_stepped={} lamp_polled={}\n",
          frame.frame, frame.interval_ms, frame.average_ms, frame.observe_us, frame.reissue_us, frame.lighting_us,
          frame.present_us, frame.lamp_poll_us, frame.reissues_direct, frame.reissues_indirect,
          frame.reissue_triangles, frame.wave_active ? 1u : 0u, frame.origin_stepped ? 1u : 0u,
          frame.lamp_polled ? 1u : 0u);
    }
    // M2.5 lamp check: lit records against the light-index tiles that reference them. Report only; the cache is not
    // touched. `unavailable(<reason>)` names a missing buffer, a stride that does not match the verified layout, or a
    // buffer over the 16 MB readback cap.
    text += "[lamp_check]\n";
    if (!census.lamp_check.available) {
      text += std::format("  unavailable({})\n", census.lamp_check.unavailable_reason);
    } else {
      text += std::format(
          "  frame={} lit={} referenced={} unref_in={} unref_out={} duplicates={} dup_unref={} highest_lit={} "
          "highest_ref={}\n",
          census.lamp_check.frame, census.lamp_check.lit, census.lamp_check.referenced,
          census.lamp_check.unreferenced_inside, census.lamp_check.unreferenced_outside, census.lamp_check.duplicates,
          census.lamp_check.duplicates_unreferenced, census.lamp_check.highest_lit,
          census.lamp_check.highest_referenced);
      for (uint32_t index = 0u; index < census.lamp_check.line_count && index < census.lamp_check.lines.size();
           ++index) {
        const WrvLampCheckEntry& lamp = census.lamp_check.lines[index];
        text += std::format("  index={} ref={} in_view={} dist={:.2f} radius={:.2f} duplicate_of={}\n", lamp.index,
                            lamp.referenced, lamp.in_view, lamp.distance, lamp.radius, lamp.duplicate_of);
      }
    }
    text += "[reasons]\n";
    for (size_t index = 0u; index < census.reason_codes.size(); ++index) {
      text += std::format("  {}: {}\n", index,
                          census.reason_codes[index] != nullptr ? census.reason_codes[index] : "none");
    }
  }
  {
    const std::shared_lock lock(g_log_ring.mutex);
    const auto& ring = g_log_ring;
    text += "[log]\n";
    for (size_t index = 0u; index < ring.count; ++index) {
      text += "  " + ring.lines[(ring.next + ring.lines.size() - ring.count + index) % ring.lines.size()] + "\n";
    }
  }

  CopyTextToClipboard(text, "report");
}

// M2.10 profiler Copy Report: one paste-ready block built by the profiler's text builder and copied through the same
// clipboard path, feedback and log line as the full Debug Log report.
inline void CopyProfilerReportToClipboard(const char* game) {
  CopyTextToClipboard(profiler::BuildReportText(game), "profiler");
}

}  // namespace falcom_wrv
