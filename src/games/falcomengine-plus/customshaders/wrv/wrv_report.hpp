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

#include <Windows.h>
#include <d3d11.h>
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

#include "../../../../utils/state.hpp"
#include "../../world/game_lights.hpp"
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
inline constexpr size_t MAX_OVERLAP_KEYS = 16384u;
inline constexpr uint64_t COPY_FEEDBACK_MS = 2000u;

// Bound to the WRV Debug Log setting; the atomics below are its render-thread mirror.
inline float g_debug_log_enabled = 0.f;
inline std::atomic<bool> g_diag_enabled{false};
inline WrvLogRing g_log_ring;
inline WrvDiagSnapshot g_wrv_snapshot;
inline std::atomic<uint64_t> g_copy_feedback_tick{0u};
inline std::atomic<uint32_t> g_copy_feedback_chars{0u};

inline void SyncDebugLog() {
  const bool enabled = g_debug_log_enabled >= 0.5f;
  g_diag_enabled.store(enabled, std::memory_order_relaxed);
  g_log_ring.enabled.store(enabled, std::memory_order_relaxed);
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
  uint32_t count = 0u;
  uint32_t instance_count = 1u;
  uint32_t first = 0u;
  uint32_t vertex_offset = 0u;
  uint32_t first_instance = 0u;
};

struct RenderState {
  uint64_t frame = 0u;
  uint64_t draws_observed = 0u;
  uint64_t frame_lighting_draws = 0u;
  uint64_t frame_water_draws = 0u;
  uint64_t frame_shadow_draws = 0u;
  uint64_t frame_gbuffer_draws = 0u;
  uint64_t frame_forward_draws = 0u;
  uint64_t frame_glass_draws = 0u;
  uint64_t frame_opaque_draws = 0u;
  uint32_t frame_max_rtvs = 0u;
  uint32_t frame_rt0_fmt = 0u;
  std::unordered_map<uint32_t, uint32_t> frame_glass_hash_draws = {};
  std::unordered_set<uint64_t> shadow_keys = {};
  std::unordered_set<uint64_t> gbuffer_keys = {};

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

  uint32_t depth_w = 0u;
  uint32_t depth_h = 0u;
  uint32_t depth_fmt = 0u;
  bool depth_inverted = false;
  float view_proj[16] = {};
  bool view_proj_valid = false;

  // camera position = viewInv_g translation, cb_scene floats 19 / 23 / 27 (c4.w, c5.w, c6.w).
  float camera_pos[3] = {};
  bool camera_valid = false;
  // Direction from the camera toward the sun, i.e. -lightDirection_g (cb_scene c26, floats 104..106).
  uint32_t sun_azimuth_mask = 0u;
  // Horizontal sectors 45 degrees wide, one bit per sector, around the camera.
  uint32_t lamp_azimuth_mask = 0u;

  uint64_t lamp_sample_frame = std::numeric_limits<uint64_t>::max();
  bool lamp_sample_valid = false;
  uint64_t lamp_total_count = 0u;
  uint64_t lamp_off_frustum_count = 0u;

  uint32_t swapchain_w = 0u;
  uint32_t swapchain_h = 0u;
  uint32_t swapchain_fmt = 0u;
  std::string adapter_desc;

  std::array<QueryTriple, TIMING_SLOT_COUNT> timing_slots = {};
  uint32_t timing_slot = 0u;
  bool frame_timing_open = false;
  float total_ms = 0.f;
  QueryTriple producer_timing = {};

  StagingSlot cb_staging = {};
  StagingSlot lamps_staging = {};
  uint64_t cb_copy_frame = std::numeric_limits<uint64_t>::max();
  uint64_t lamps_copy_frame = std::numeric_limits<uint64_t>::max();
};

inline RenderState g_render;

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

inline void CloseProducerTiming(ID3D11DeviceContext* context) {
  QueryTripleEnd(context, &g_render.producer_timing);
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

inline uint64_t OverlapKey(ID3D11DeviceContext* context, const DrawCall& call) {
  ID3D11Buffer* vb = nullptr;
  UINT vb_stride = 0u;
  UINT vb_offset = 0u;
  context->IAGetVertexBuffers(0u, 1u, &vb, &vb_stride, &vb_offset);
  ID3D11Buffer* ib = nullptr;
  DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
  UINT ib_offset = 0u;
  context->IAGetIndexBuffer(&ib, &ib_format, &ib_offset);
  uint64_t key = 0x9E3779B97F4A7C15ull;
  const auto mix = [&key](uint64_t value) {
    key ^= value + 0x9E3779B97F4A7C15ull + (key << 6u) + (key >> 2u);
  };
  mix(reinterpret_cast<uintptr_t>(vb));
  mix(reinterpret_cast<uintptr_t>(ib));
  mix(static_cast<uint64_t>(vb_offset) << 32u | ib_offset);
  mix(static_cast<uint64_t>(call.first) << 32u | call.count);
  if (vb != nullptr) vb->Release();
  if (ib != nullptr) ib->Release();
  return key;
}

inline void ObserveLightingDraw(ID3D11DeviceContext* context, uint32_t ps_hash, const DrawCall& call) {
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
  std::array<ID3D11ShaderResourceView*, 3> reserved = {};
  context->PSGetShaderResources(51u, 3u, reserved.data());
  uint32_t free_mask = 0u;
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
      resource->Release();
    }
    ssgi_srv->Release();
  }

  // cb_scene: projection (float 32) and view-projection (float 64) drive the
  // depth polarity and the off-frustum lamp test.
  if (g_render.cb_copy_frame != g_render.frame) {
    ID3D11Buffer* cb = nullptr;
    context->PSGetConstantBuffers(0u, 1u, &cb);
    if (cb != nullptr && !g_render.cb_staging.pending) {
      const D3D11_BUFFER_DESC desc = [cb]() {
        D3D11_BUFFER_DESC value = {};
        cb->GetDesc(&value);
        return value;
      }();
      ID3D11Device* device = nullptr;
      context->GetDevice(&device);
      const uint32_t bytes = std::min<uint32_t>(desc.ByteWidth, 512u);
      if (EnsureStaging(device, &g_render.cb_staging, bytes)) {
        const D3D11_BOX box = {.left = 0u, .top = 0u, .front = 0u,
                               .right = bytes, .bottom = 1u, .back = 1u};
        context->CopySubresourceRegion(g_render.cb_staging.buffer, 0u, 0u, 0u, 0u, cb, 0u, &box);
        g_render.cb_staging.pending = true;
        g_render.cb_staging.waiting_presents = 0u;
        g_render.cb_copy_frame = g_render.frame;
      }
      if (device != nullptr) device->Release();
    }
    if (cb != nullptr) cb->Release();
  }

  if (g_render.frame % LAMP_READBACK_INTERVAL == 0u && g_render.lamp_sample_frame != g_render.frame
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
            context->CopySubresourceRegion(g_render.lamps_staging.buffer, 0u, 0u, 0u, 0u, resource, 0u, &box);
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
  g_render.free_srv_slots_verified = free_mask;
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
    const float* data = static_cast<const float*>(mapped.pData);
    if (data != nullptr && slot.bytes >= 96u * sizeof(float)) {
      const float projection_w = data[32u + 11u];
      const float projection_a = projection_w != 0.f ? (data[32u + 10u] / projection_w) : 1.f;
      g_render.depth_inverted = std::abs(projection_a) < 0.5f;
      std::memcpy(g_render.view_proj, data + 64u, sizeof(g_render.view_proj));
      g_render.view_proj_valid = true;
    }
    if (data != nullptr && slot.bytes >= 31u * sizeof(float)) {
      g_render.camera_pos[0] = data[19u];
      g_render.camera_pos[1] = data[23u];
      g_render.camera_pos[2] = data[27u];
      g_render.camera_valid = true;
    }
    // lightDirection_g points from the light to the scene, so the sun sits opposite it.
    // It is zero when there is no sun this frame, which must not produce an octant.
    if (data != nullptr && slot.bytes >= 107u * sizeof(float)) {
      const float sun_x = -data[104u];
      const float sun_z = -data[106u];
      g_render.sun_azimuth_mask =
          (std::abs(sun_x) + std::abs(sun_z) > 1e-6f) ? AzimuthOctantBit(sun_x, sun_z) : 0u;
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
      } else {
        frustum_valid = false;
      }
    }
    if (frustum_valid) {
      const auto* records = static_cast<const falcom_world::game_lights::LightParamCpu*>(mapped.pData);
      const uint64_t record_count = slot.bytes / static_cast<uint32_t>(sizeof(falcom_world::game_lights::LightParamCpu));
      uint64_t lit_count = 0u;
      uint64_t off_frustum = 0u;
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
      g_render.lamp_azimuth_mask = shadow_azimuth_mask;
      g_render.lamp_sample_valid = true;
      g_log_ring.Push(g_render.frame, "lamps",
                      std::format("records={} lit={} off_frustum={}", record_count, lit_count, off_frustum));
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

inline void ObserveDraw(reshade::api::command_list* cmd_list, const DrawCall& call) {
  if (!g_diag_enabled.load(std::memory_order_relaxed)) return;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;

  CloseProducerTiming(context);
  BeginFrameTiming(context);
  g_render.draws_observed += 1u;

  const uint32_t ps_hash = renodx::utils::state::GetCurrentShaderHash(
      cmd_list, reshade::api::pipeline_stage::pixel_shader);

  std::array<ID3D11RenderTargetView*, 8> rtvs = {};
  ID3D11DepthStencilView* dsv = nullptr;
  context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
  uint32_t rtv_count = 0u;
  for (auto* rtv : rtvs) {
    if (rtv != nullptr) rtv_count += 1u;
  }

  const bool shadow_candidate = (dsv != nullptr && rtv_count == 0u);
  const bool gbuffer_draw = (dsv != nullptr && rtv_count >= 2u);
  if (shadow_candidate) {
    g_render.frame_shadow_draws += 1u;
    if (g_render.shadow_keys.size() < MAX_OVERLAP_KEYS) {
      g_render.shadow_keys.insert(OverlapKey(context, call));
    }
  } else if (gbuffer_draw) {
    g_render.frame_gbuffer_draws += 1u;
    if (g_render.gbuffer_keys.size() < MAX_OVERLAP_KEYS) {
      g_render.gbuffer_keys.insert(OverlapKey(context, call));
    }
  }

  ID3D11ShaderResourceView* env_srv = nullptr;
  if (dsv != nullptr && rtv_count >= 1u) {
    context->PSGetShaderResources(17u, 1u, &env_srv);
  }
  const bool known_pass = IsKnownHash(ps_hash, LIGHTING_HASHES) || IsKnownHash(ps_hash, WATER_SSR_HASHES);
  if (env_srv != nullptr && !known_pass) {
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
    g_render.frame_max_rtvs = std::max(g_render.frame_max_rtvs, rtv_count);
    if (g_render.frame_rt0_fmt == 0u && rtvs[0] != nullptr) {
      D3D11_RENDER_TARGET_VIEW_DESC desc = {};
      rtvs[0]->GetDesc(&desc);
      g_render.frame_rt0_fmt = static_cast<uint32_t>(desc.Format);
    }
    if (blend_enabled) {
      g_render.frame_glass_draws += 1u;
      g_render.frame_glass_hash_draws[ps_hash] += 1u;
    } else {
      g_render.frame_opaque_draws += 1u;
    }
    if (!g_render.forward_seen) {
      g_render.forward_seen = true;
      g_log_ring.Push(g_render.frame, "forward",
                      std::format("first t17 draw ps=0x{:08X} blended={}", ps_hash, blend_enabled));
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
          QueryTripleBegin(context, &g_render.producer_timing);
        }
        resource->Release();
      }
    }
  }

  if (IsKnownHash(ps_hash, LIGHTING_HASHES)) {
    ObserveLightingDraw(context, ps_hash, call);
  } else if (IsKnownHash(ps_hash, WATER_SSR_HASHES)) {
    ObserveWaterSsrDraw(ps_hash);
  }

  for (auto* rtv : rtvs) {
    if (rtv != nullptr) rtv->Release();
  }
  if (dsv != nullptr) dsv->Release();
  if (env_srv != nullptr) env_srv->Release();
}

// Compute dispatches that write the t9 resource identify the Kai SSGI producer.
inline void ObserveDispatch(reshade::api::command_list* cmd_list) {
  if (!g_diag_enabled.load(std::memory_order_relaxed)) return;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr || context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  CloseProducerTiming(context);
  if (g_render.kai_ssgi_t9_resource == 0u) return;
  std::array<ID3D11UnorderedAccessView*, 8> uavs = {};
  context->CSGetUnorderedAccessViews(0u, static_cast<UINT>(uavs.size()), uavs.data());
  for (auto* uav : uavs) {
    if (uav == nullptr) continue;
    ID3D11Resource* resource = nullptr;
    uav->GetResource(&resource);
    if (resource != nullptr) {
      if (reinterpret_cast<uintptr_t>(resource) == g_render.kai_ssgi_t9_resource) {
        const uint32_t producer_hash =
            renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::compute_shader);
        if (g_render.kai_ssgi_producer_hash == 0u) {
          g_log_ring.Push(g_render.frame, "ssgi", std::format("t9 producer cs=0x{:08X}", producer_hash));
        }
        g_render.kai_ssgi_producer_hash = producer_hash;
        QueryTripleBegin(context, &g_render.producer_timing);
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
  census.shadow_draw_count = g_render.frame_shadow_draws;
  census.gbuffer_draw_count = g_render.frame_gbuffer_draws;
  const size_t total_keys = g_render.shadow_keys.size() + g_render.gbuffer_keys.size();
  if (total_keys != 0u) {
    size_t intersection = 0u;
    for (const uint64_t key : g_render.gbuffer_keys) {
      if (g_render.shadow_keys.contains(key)) intersection += 1u;
    }
    const size_t shared = g_render.shadow_keys.size() + g_render.gbuffer_keys.size() - intersection;
    census.vb_ib_overlap_ratio = shared != 0u ? static_cast<float>(intersection) / static_cast<float>(shared) : 0.f;
  }
  const uint32_t shadow_azimuth_mask = g_render.lamp_azimuth_mask | g_render.sun_azimuth_mask;
  census.shadow_azimuth_coverage_8octants = shadow_azimuth_mask;
  census.lamp_total_count = g_render.lamp_total_count;
  census.lamp_off_frustum_count = g_render.lamp_off_frustum_count;
  census.fwd_t17_glass_draws = g_render.frame_glass_draws;
  census.fwd_t17_opaque_draws = g_render.frame_opaque_draws;
  uint32_t max_hash_draws = 0u;
  for (const auto& [hash, draws] : g_render.frame_glass_hash_draws) {
    max_hash_draws = std::max(max_hash_draws, draws);
  }
  census.fwd_t17_glass_pass_count = g_render.frame_glass_draws == 0u ? 0u : (max_hash_draws > 1u ? 2u : 1u);
  census.fwd_t17_rt0_fmt = g_render.frame_rt0_fmt;
  census.fwd_t17_max_rtvs = g_render.frame_max_rtvs;
  census.fwd_t17_computed_o1w_shaders = static_cast<uint32_t>(g_render.frame_glass_hash_draws.size());

  census.reason_codes[0] = WrvReasonName(g_render.lighting_seen ? WrvReasonCode::NONE : WrvReasonCode::NO_LIGHTING_DRAW);
  census.reason_codes[1] = WrvReasonName(g_render.water_seen ? WrvReasonCode::NONE : WrvReasonCode::NO_WATER_SSR_DRAW);
  census.reason_codes[2] =
      WrvReasonName(g_render.frame_shadow_draws != 0u ? WrvReasonCode::NONE : WrvReasonCode::NO_SHADOW_DRAWS);
  census.reason_codes[3] =
      WrvReasonName(g_render.frame_forward_draws != 0u ? WrvReasonCode::NONE : WrvReasonCode::NO_FORWARD_T17_DRAWS);
  census.reason_codes[4] = WrvReasonName(g_render.kai_ssgi_producer_hash != 0u ? WrvReasonCode::NONE
                                                                             : WrvReasonCode::KAI_SSGI_PRODUCER_UNKNOWN);
  census.reason_codes[5] =
      WrvReasonName(g_render.lamp_sample_valid ? WrvReasonCode::NONE : WrvReasonCode::LAMP_READBACK_UNAVAILABLE);
  census.reason_codes[6] = WrvReasonName(shadow_azimuth_mask != 0u ? WrvReasonCode::NONE
                                                                  : WrvReasonCode::SHADOW_AZIMUTH_UNAVAILABLE);
  census.reason_codes[7] = WrvReasonName(g_diag_enabled.load(std::memory_order_relaxed) ? WrvReasonCode::NONE
                                                                                       : WrvReasonCode::DEBUG_LOG_OFF);
  census.reason_codes[8] =
      WrvReasonName(g_lighting_depth_register.load(std::memory_order_relaxed) == std::numeric_limits<uint32_t>::max()
                        ? WrvReasonCode::LIGHTING_DEPTH_REGISTER_UNKNOWN
                        : WrvReasonCode::NONE);

  const std::unique_lock lock(g_wrv_snapshot.mutex);
  g_wrv_snapshot.frame = g_render.frame;
  g_wrv_snapshot.version += 1u;
  g_wrv_snapshot.tier = WrvTier::Off;
  g_wrv_snapshot.ao_mode = WrvAoMode::Off;
  g_wrv_snapshot.debug_view = WrvDebugView::OFF;
  g_wrv_snapshot.draws_observed = g_render.draws_observed;
  g_wrv_snapshot.lighting_draws = g_render.frame_lighting_draws;
  g_wrv_snapshot.water_ssr_draws = g_render.frame_water_draws;
  g_wrv_snapshot.shadow_draws = g_render.frame_shadow_draws;
  g_wrv_snapshot.gbuffer_draws = g_render.frame_gbuffer_draws;
  g_wrv_snapshot.forward_t17_draws = g_render.frame_forward_draws;
  g_wrv_snapshot.timings.total_ms = g_render.total_ms;
  g_wrv_snapshot.census = std::move(census);
}

}  // namespace internal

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
                                     reshade::api::resource, uint64_t, uint32_t, uint32_t) {
  if (type == reshade::api::indirect_command::draw) {
    internal::ObserveDraw(cmd_list, internal::DrawCall{});
  } else if (type == reshade::api::indirect_command::draw_indexed) {
    internal::ObserveDraw(cmd_list, internal::DrawCall{.indexed = true});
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
  if (!g_diag_enabled.load(std::memory_order_relaxed)) return;
  if (queue == nullptr || swapchain == nullptr) return;
  auto* device = queue->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* immediate = queue->get_immediate_command_list();
  if (immediate == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return;

  internal::CloseProducerTiming(context);
  if (internal::g_render.frame_timing_open) {
    for (auto& slot : internal::g_render.timing_slots) {
      if (slot.open) {
        internal::QueryTripleEnd(context, &slot);
        internal::g_render.frame_timing_open = false;
        break;
      }
    }
  }
  for (auto& slot : internal::g_render.timing_slots) {
    const double milliseconds = internal::QueryTriplePoll(context, &slot);
    if (milliseconds >= 0.0) {
      internal::g_render.total_ms =
          (internal::g_render.total_ms <= 0.f
               ? static_cast<float>(milliseconds)
               : internal::g_render.total_ms * 0.9f + static_cast<float>(milliseconds) * 0.1f);
    }
  }
  const double producer_ms = internal::QueryTriplePoll(context, &internal::g_render.producer_timing);
  if (producer_ms >= 0.0) {
    internal::g_render.kai_ssgi_producer_gpu_ms = static_cast<float>(producer_ms);
  }

  internal::PollConstantBufferReadback(context);
  internal::PollLampReadback(context);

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
  internal::g_render.frame_glass_hash_draws.clear();
  internal::g_render.frame_lighting_draws = 0u;
  internal::g_render.frame_water_draws = 0u;
  internal::g_render.frame_shadow_draws = 0u;
  internal::g_render.frame_gbuffer_draws = 0u;
  internal::g_render.frame_forward_draws = 0u;
  internal::g_render.frame_glass_draws = 0u;
  internal::g_render.frame_opaque_draws = 0u;
  internal::g_render.frame_max_rtvs = 0u;
  internal::g_render.frame_rt0_fmt = 0u;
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
  auto& producer = internal::g_render.producer_timing;
  if (producer.disjoint != nullptr) producer.disjoint->Release();
  if (producer.begin != nullptr) producer.begin->Release();
  if (producer.end != nullptr) producer.end->Release();
  producer = {};
  for (auto* slot : {&internal::g_render.cb_staging, &internal::g_render.lamps_staging}) {
    if (slot->buffer != nullptr) slot->buffer->Release();
    *slot = {};
  }
  internal::g_render.frame_timing_open = false;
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
    text += std::format("[wrv_state]\n  frame={} tier={} ao_mode={} debug_view={} draws_observed={}\n", snapshot.frame,
                        snapshot.tier == WrvTier::Off ? "off" : (snapshot.tier == WrvTier::Low ? "low"
                            : (snapshot.tier == WrvTier::Mid ? "mid" : "high")),
                        snapshot.ao_mode == WrvAoMode::Off ? "off" : (snapshot.ao_mode == WrvAoMode::HybridMacro
                            ? "hybrid_macro" : "unified"),
                        static_cast<uint32_t>(snapshot.debug_view), snapshot.draws_observed);
    const WrvPassTimings& timings = snapshot.timings;
    text += std::format("[timings_ms]\n  total={:.3f} voxelize={:.3f} radiance={:.3f} inject={:.3f} relight={:.3f} "
                        "mips={:.3f} diffuse_ao={:.3f} svgf_gi={:.3f} svgf_ao={:.3f} mat_extract={:.3f} hiz={:.3f} "
                        "sssr={:.3f} dnsr={:.3f} water={:.3f} forward={:.3f}\n",
                        timings.total_ms, timings.voxelize_ms, timings.radiance_ms, timings.inject_ms, timings.relight_ms,
                        timings.mips_ms, timings.diffuse_ao_ms, timings.svgf_gi_ms, timings.svgf_ao_ms,
                        timings.mat_extract_ms, timings.hiz_ms, timings.sssr_ms, timings.dnsr_ms, timings.water_ms,
                        timings.forward_ms);
    text += std::format("[counts]\n  lighting_draws={} water_ssr_draws={} shadow_draws={} gbuffer_draws={} "
                        "forward_t17_draws={}\n",
                        snapshot.lighting_draws, snapshot.water_ssr_draws, snapshot.shadow_draws, snapshot.gbuffer_draws,
                        snapshot.forward_t17_draws);
    text += std::format("[m0_census]\n  lighting_ps=0x{:08X} water_ssr_ps=0x{:08X} free_srv_t51_53_mask={}\n"
                        "  kai_ssgi_t9=0x{:X} producer=0x{:08X} producer_ms={:.3f}\n"
                        "  shadow_draws={} gbuffer_draws={} vb_ib_overlap={:.3f} shadow_octants=0x{:02X}\n"
                        "  lamps={} off_frustum={}\n"
                        "  fwd_t17_glass={} fwd_t17_opaque={} glass_passes={} rt0_fmt={} max_rtvs={} o1w_shaders={}\n",
                        census.lighting_ps_hash, census.water_ssr_ps_hash, census.free_srv_slots_verified,
                        census.kai_ssgi_t9_res_handle, census.kai_ssgi_producer_hash, census.kai_ssgi_producer_gpu_ms,
                        census.shadow_draw_count, census.gbuffer_draw_count, census.vb_ib_overlap_ratio,
                        census.shadow_azimuth_coverage_8octants, census.lamp_total_count, census.lamp_off_frustum_count,
                        census.fwd_t17_glass_draws, census.fwd_t17_opaque_draws, census.fwd_t17_glass_pass_count,
                        census.fwd_t17_rt0_fmt, census.fwd_t17_max_rtvs, census.fwd_t17_computed_o1w_shaders);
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
    g_log_ring.Push(internal::g_render.frame, "report", std::format("copied {} characters", text.size()));
  } else {
    g_log_ring.Push(internal::g_render.frame, "report", "clipboard copy failed");
  }
}

}  // namespace falcom_wrv
