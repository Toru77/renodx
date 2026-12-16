#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <shared_mutex>
#include <string>

#include <include/reshade.hpp>

#include "./opt_report.hpp"

namespace falcom_opt::timer {

inline constexpr uint32_t SLOT_COUNT = 4u;
inline constexpr uint32_t MAX_TRANSITIONS = 32u;
inline constexpr double EMA_ALPHA = 0.05;

enum class PassBucket : uint8_t {
  NONE = 0u,
  SHADOWS = 1u,
  GBUFFER_WORLD = 2u,
  GBUFFER_SKINNED = 3u,
  TRANSPARENT_WATER = 4u,
  OTHER = 5u,
  COUNT = 6u,
};

inline constexpr size_t BUCKET_COUNT = static_cast<size_t>(PassBucket::COUNT);

struct FrameSlot {
  ID3D11Query* disjoint = nullptr;
  ID3D11Query* frame_start = nullptr;
  ID3D11Query* frame_end = nullptr;
  std::array<ID3D11Query*, MAX_TRANSITIONS> transition_queries = {};
  std::array<PassBucket, MAX_TRANSITIONS> transition_buckets = {};
  uint32_t transition_count = 0u;
  bool pending = false;
};

struct TimerState {
  mutable std::shared_mutex mutex;
  std::array<FrameSlot, SLOT_COUNT> slots = {};
  uint32_t write_slot = 0u;
  bool frame_open = false;
  bool frame_suppressed = false;
  bool queries_failed = false;
  PassBucket current_bucket = PassBucket::NONE;
  bool has_seen_gbuffer_this_frame = false;
  double frame_gpu_last_ms = 0.0;
  double frame_gpu_avg_ms = 0.0;
  bool has_gpu_sample = false;
  std::array<double, BUCKET_COUNT> bucket_gpu_last_ms = {};
  std::array<double, BUCKET_COUNT> bucket_gpu_avg_ms = {};
  std::array<bool, BUCKET_COUNT> bucket_has_sample = {};
  uint64_t disjoint_skipped = 0u;
  LARGE_INTEGER last_present_qpc = {};
  bool has_last_present = false;
  double frame_cpu_last_ms = 0.0;
  double frame_cpu_avg_ms = 0.0;
  bool has_cpu_sample = false;
};

inline TimerState g_state;

inline void ObservePass(reshade::api::command_list* cmd_list, bool is_dispatch, bool is_indexed, bool is_indirect,
                        uint32_t vertex_count) {
  if (cmd_list == nullptr) return;
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));
  if (ctx == nullptr) return;

  uint32_t slot_index = 0u;
  bool queries_missing = false;
  {
    const std::shared_lock lock(g_state.mutex);
    if (g_state.queries_failed || g_state.frame_suppressed) return;
    slot_index = g_state.write_slot;
    queries_missing = g_state.slots[slot_index].disjoint == nullptr;
  }
  if (queries_missing) {
    auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));
    if (native_device == nullptr) return;
    const D3D11_QUERY_DESC disjoint_desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
    const D3D11_QUERY_DESC timestamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
    FrameSlot created{};
    bool created_ok = SUCCEEDED(native_device->CreateQuery(&disjoint_desc, &created.disjoint));
    if (created_ok) created_ok = SUCCEEDED(native_device->CreateQuery(&timestamp_desc, &created.frame_start));
    if (created_ok) created_ok = SUCCEEDED(native_device->CreateQuery(&timestamp_desc, &created.frame_end));
    for (uint32_t i = 0u; created_ok && i < MAX_TRANSITIONS; ++i) {
      if (FAILED(native_device->CreateQuery(&timestamp_desc, &created.transition_queries[i]))) {
        created.transition_queries[i] = nullptr;
        created_ok = false;
      }
    }
    const auto release_slot = [](FrameSlot& slot) {
      if (slot.disjoint != nullptr) slot.disjoint->Release();
      if (slot.frame_start != nullptr) slot.frame_start->Release();
      if (slot.frame_end != nullptr) slot.frame_end->Release();
      for (auto* query : slot.transition_queries) {
        if (query != nullptr) query->Release();
      }
      slot = FrameSlot{};
    };
    if (!created_ok) {
      release_slot(created);
      const std::unique_lock lock(g_state.mutex);
      g_state.queries_failed = true;
      return;
    }
    bool stored = false;
    {
      const std::unique_lock lock(g_state.mutex);
      if (g_state.slots[slot_index].disjoint == nullptr) {
        g_state.slots[slot_index] = created;
        stored = true;
      }
    }
    if (!stored) release_slot(created);
  }

  ID3D11Query* open_disjoint = nullptr;
  ID3D11Query* open_frame_start = nullptr;
  bool open_frame = false;
  {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.queries_failed || g_state.frame_suppressed) return;
    if (!g_state.frame_open) {
      auto& slot = g_state.slots[g_state.write_slot];
      if (slot.pending) {
        g_state.frame_suppressed = true;
        return;
      }
      slot.transition_count = 0u;
      g_state.current_bucket = PassBucket::NONE;
      g_state.has_seen_gbuffer_this_frame = false;
      g_state.frame_open = true;
      open_frame = true;
      open_disjoint = slot.disjoint;
      open_frame_start = slot.frame_start;
    }
  }
  if (open_frame) {
    if (open_disjoint != nullptr) ctx->Begin(open_disjoint);
    if (open_frame_start != nullptr) ctx->End(open_frame_start);
  }

  PassBucket bucket = PassBucket::OTHER;
  if (!is_dispatch) {
    ID3D11RenderTargetView* rtvs[4] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(4u, rtvs, &dsv);
    uint32_t rtv_count = 0u;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) rtv_count += 1u;
    }
    uint32_t dsv_width = 0u;
    uint32_t dsv_height = 0u;
    DXGI_FORMAT dsv_format = DXGI_FORMAT_UNKNOWN;
    bool dsv_valid = false;
    if (dsv != nullptr) {
      ID3D11Resource* resource = nullptr;
      dsv->GetResource(&resource);
      if (resource != nullptr) {
        D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        resource->GetType(&dimension);
        if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
          D3D11_TEXTURE2D_DESC desc = {};
          static_cast<ID3D11Texture2D*>(resource)->GetDesc(&desc);
          dsv_width = desc.Width;
          dsv_height = desc.Height;
          dsv_format = desc.Format;
          dsv_valid = true;
        }
        resource->Release();
      }
    }
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) rtv->Release();
    }
    if (dsv != nullptr) dsv->Release();

    bool gbuffer_seen = false;
    {
      const std::shared_lock lock(g_state.mutex);
      gbuffer_seen = g_state.has_seen_gbuffer_this_frame;
    }
    const bool shadow_format = dsv_format == DXGI_FORMAT_R16_TYPELESS || dsv_format == DXGI_FORMAT_D16_UNORM
        || dsv_format == DXGI_FORMAT_R32_TYPELESS;
    if (dsv_valid && dsv_width == dsv_height && dsv_width >= 1024u && shadow_format && rtv_count <= 1u) {
      bucket = PassBucket::SHADOWS;
    } else if (rtv_count >= 3u && dsv_valid && dsv_width >= 1280u && is_indirect) {
      bucket = PassBucket::GBUFFER_WORLD;
    } else if (rtv_count >= 3u && dsv_valid && dsv_width >= 1280u && !is_indirect) {
      bucket = PassBucket::GBUFFER_SKINNED;
    } else if (gbuffer_seen && dsv_valid && rtv_count >= 1u && rtv_count <= 3u && dsv_width >= 1280u
               && (vertex_count > 6u || is_indexed)) {
      bucket = PassBucket::TRANSPARENT_WATER;
    }
  }

  ID3D11Query* transition_query = nullptr;
  {
    const std::unique_lock lock(g_state.mutex);
    auto& slot = g_state.slots[g_state.write_slot];
    if (bucket == PassBucket::GBUFFER_WORLD || bucket == PassBucket::GBUFFER_SKINNED) {
      g_state.has_seen_gbuffer_this_frame = true;
    }
    if (bucket != g_state.current_bucket) {
      if (slot.transition_count < MAX_TRANSITIONS) {
        transition_query = slot.transition_queries[slot.transition_count];
        slot.transition_buckets[slot.transition_count] = bucket;
        slot.transition_count += 1u;
      }
      g_state.current_bucket = bucket;
    }
  }
  if (transition_query != nullptr) ctx->End(transition_query);
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t /*instance_count*/,
                   uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  ObservePass(cmd_list, false, false, false, vertex_count);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t /*index_count*/,
                          uint32_t /*instance_count*/, uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  ObservePass(cmd_list, false, true, false, 0u);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource /*buffer*/, uint64_t /*offset*/,
                                     uint32_t /*draw_count*/, uint32_t /*stride*/) {
  if (type == reshade::api::indirect_command::draw || type == reshade::api::indirect_command::draw_indexed) {
    ObservePass(cmd_list, false, type == reshade::api::indirect_command::draw_indexed, true, 0u);
  } else {
    ObservePass(cmd_list, true, false, false, 0u);
  }
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t /*group_count_x*/, uint32_t /*group_count_y*/,
                       uint32_t /*group_count_z*/) {
  ObservePass(cmd_list, true, false, false, 0u);
  return false;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  LARGE_INTEGER qpc_now = {};
  LARGE_INTEGER qpc_frequency = {};
  QueryPerformanceCounter(&qpc_now);
  QueryPerformanceFrequency(&qpc_frequency);
  {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.has_last_present && qpc_frequency.QuadPart > 0
        && qpc_now.QuadPart >= g_state.last_present_qpc.QuadPart) {
      const double cpu_ms = static_cast<double>(qpc_now.QuadPart - g_state.last_present_qpc.QuadPart) * 1000.0
          / static_cast<double>(qpc_frequency.QuadPart);
      g_state.frame_cpu_last_ms = cpu_ms;
      if (g_state.has_cpu_sample) {
        g_state.frame_cpu_avg_ms = g_state.frame_cpu_avg_ms * (1.0 - EMA_ALPHA) + cpu_ms * EMA_ALPHA;
      } else {
        g_state.frame_cpu_avg_ms = cpu_ms;
        g_state.has_cpu_sample = true;
      }
    }
    g_state.last_present_qpc = qpc_now;
    g_state.has_last_present = true;
  }

  if (queue == nullptr) return;
  auto* device = queue->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* immediate = queue->get_immediate_command_list();
  if (immediate == nullptr) return;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));
  if (ctx == nullptr) return;

  const bool diag = falcom_opt::g_diag_enabled.load(std::memory_order_relaxed);
  if (!diag) {
    ID3D11Query* end_query = nullptr;
    ID3D11Query* disjoint_query = nullptr;
    bool close_frame = false;
    {
      const std::unique_lock lock(g_state.mutex);
      g_state.frame_suppressed = false;
      if (g_state.frame_open) {
        auto& slot = g_state.slots[g_state.write_slot];
        end_query = slot.frame_end;
        disjoint_query = slot.disjoint;
        slot.transition_count = 0u;
        slot.pending = true;
        g_state.frame_open = false;
        g_state.current_bucket = PassBucket::NONE;
        g_state.has_seen_gbuffer_this_frame = false;
        g_state.write_slot = (g_state.write_slot + 1u) % SLOT_COUNT;
        close_frame = true;
      }
    }
    if (close_frame) {
      if (end_query != nullptr) ctx->End(end_query);
      if (disjoint_query != nullptr) ctx->End(disjoint_query);
    }
    return;
  }

  ID3D11Query* end_query = nullptr;
  ID3D11Query* disjoint_query = nullptr;
  uint32_t closed_slot = 0u;
  bool close_frame = false;
  {
    const std::unique_lock lock(g_state.mutex);
    g_state.frame_suppressed = false;
    if (g_state.frame_open) {
      auto& slot = g_state.slots[g_state.write_slot];
      end_query = slot.frame_end;
      disjoint_query = slot.disjoint;
      closed_slot = g_state.write_slot;
      g_state.frame_open = false;
      g_state.current_bucket = PassBucket::NONE;
      g_state.has_seen_gbuffer_this_frame = false;
      close_frame = true;
    }
  }
  if (close_frame) {
    if (end_query != nullptr) ctx->End(end_query);
    if (disjoint_query != nullptr) ctx->End(disjoint_query);
    const std::unique_lock lock(g_state.mutex);
    g_state.slots[closed_slot].pending = true;
    g_state.write_slot = (g_state.write_slot + 1u) % SLOT_COUNT;
  }

  for (uint32_t offset = 0u; offset < SLOT_COUNT; ++offset) {
    uint32_t slot_index = 0u;
    FrameSlot local{};
    bool pending = false;
    {
      const std::shared_lock lock(g_state.mutex);
      slot_index = (g_state.write_slot + offset) % SLOT_COUNT;
      const auto& slot = g_state.slots[slot_index];
      if (!slot.pending) continue;
      local = slot;
      pending = true;
    }
    if (!pending) continue;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint_data = {};
    const HRESULT disjoint_result = ctx->GetData(local.disjoint, &disjoint_data, sizeof(disjoint_data),
                                                 D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (disjoint_result == S_FALSE) continue;
    bool valid = false;
    double frame_gpu_ms = 0.0;
    std::array<double, BUCKET_COUNT> bucket_ms = {};
    if (disjoint_result == S_OK && disjoint_data.Disjoint == FALSE && disjoint_data.Frequency > 0u
        && local.frame_start != nullptr && local.frame_end != nullptr) {
      UINT64 start_ts = 0u;
      UINT64 end_ts = 0u;
      if (ctx->GetData(local.frame_start, &start_ts, sizeof(start_ts), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
          && ctx->GetData(local.frame_end, &end_ts, sizeof(end_ts), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK
          && end_ts >= start_ts) {
        valid = true;
        frame_gpu_ms = static_cast<double>(end_ts - start_ts) * 1000.0
            / static_cast<double>(disjoint_data.Frequency);
        const uint32_t transition_count = local.transition_count < MAX_TRANSITIONS
            ? local.transition_count
            : MAX_TRANSITIONS;
        std::array<UINT64, MAX_TRANSITIONS> stamps = {};
        bool transitions_ok = true;
        for (uint32_t i = 0u; i < transition_count; ++i) {
          if (local.transition_queries[i] == nullptr
              || ctx->GetData(local.transition_queries[i], &stamps[i], sizeof(UINT64),
                              D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
            transitions_ok = false;
            break;
          }
        }
        if (transitions_ok) {
          for (uint32_t i = 0u; i < transition_count; ++i) {
            const UINT64 next_ts = (i + 1u < transition_count) ? stamps[i + 1u] : end_ts;
            if (next_ts < stamps[i]) continue;
            const PassBucket bucket = local.transition_buckets[i];
            if (bucket == PassBucket::NONE || bucket == PassBucket::COUNT) continue;
            bucket_ms[static_cast<size_t>(bucket)] += static_cast<double>(next_ts - stamps[i]) * 1000.0
                / static_cast<double>(disjoint_data.Frequency);
          }
        }
      }
    }
    {
      const std::unique_lock lock(g_state.mutex);
      auto& slot = g_state.slots[slot_index];
      slot.pending = false;
      slot.transition_count = 0u;
      if (valid) {
        g_state.frame_gpu_last_ms = frame_gpu_ms;
        if (g_state.has_gpu_sample) {
          g_state.frame_gpu_avg_ms =
              g_state.frame_gpu_avg_ms * (1.0 - EMA_ALPHA) + frame_gpu_ms * EMA_ALPHA;
        } else {
          g_state.frame_gpu_avg_ms = frame_gpu_ms;
          g_state.has_gpu_sample = true;
        }
        for (size_t index = 1u; index < BUCKET_COUNT; ++index) {
          g_state.bucket_gpu_last_ms[index] = bucket_ms[index];
          if (g_state.bucket_has_sample[index]) {
            g_state.bucket_gpu_avg_ms[index] =
                g_state.bucket_gpu_avg_ms[index] * (1.0 - EMA_ALPHA) + bucket_ms[index] * EMA_ALPHA;
          } else {
            g_state.bucket_gpu_avg_ms[index] = bucket_ms[index];
            g_state.bucket_has_sample[index] = true;
          }
        }
      } else {
        g_state.disjoint_skipped += 1u;
      }
    }
  }

  double frame_gpu_last = 0.0;
  double frame_gpu_avg = 0.0;
  double frame_cpu_last = 0.0;
  double frame_cpu_avg = 0.0;
  std::array<double, BUCKET_COUNT> bucket_last = {};
  std::array<double, BUCKET_COUNT> bucket_avg = {};
  uint64_t disjoint_skipped = 0u;
  {
    const std::shared_lock lock(g_state.mutex);
    frame_gpu_last = g_state.frame_gpu_last_ms;
    frame_gpu_avg = g_state.frame_gpu_avg_ms;
    frame_cpu_last = g_state.frame_cpu_last_ms;
    frame_cpu_avg = g_state.frame_cpu_avg_ms;
    bucket_last = g_state.bucket_gpu_last_ms;
    bucket_avg = g_state.bucket_gpu_avg_ms;
    disjoint_skipped = g_state.disjoint_skipped;
  }
  constexpr size_t SHADOWS_INDEX = static_cast<size_t>(PassBucket::SHADOWS);
  constexpr size_t GBUFFER_WORLD_INDEX = static_cast<size_t>(PassBucket::GBUFFER_WORLD);
  constexpr size_t GBUFFER_SKINNED_INDEX = static_cast<size_t>(PassBucket::GBUFFER_SKINNED);
  constexpr size_t TRANSPARENT_WATER_INDEX = static_cast<size_t>(PassBucket::TRANSPARENT_WATER);
  constexpr size_t OTHER_INDEX = static_cast<size_t>(PassBucket::OTHER);
  const std::string section = std::format(
      "[timer]\n"
      "frame_gpu_ms: last={:.3f} avg={:.3f}\n"
      "frame_cpu_ms: last={:.3f} avg={:.3f}\n"
      "shadows_gpu_ms: last={:.3f} avg={:.3f}\n"
      "gbuffer_world_gpu_ms: last={:.3f} avg={:.3f}\n"
      "gbuffer_skinned_gpu_ms: last={:.3f} avg={:.3f}\n"
      "transparent_water_gpu_ms: last={:.3f} avg={:.3f}\n"
      "other_gpu_ms: last={:.3f} avg={:.3f}\n"
      "disjoint_skipped: {}",
      frame_gpu_last, frame_gpu_avg, frame_cpu_last, frame_cpu_avg, bucket_last[SHADOWS_INDEX],
      bucket_avg[SHADOWS_INDEX], bucket_last[GBUFFER_WORLD_INDEX], bucket_avg[GBUFFER_WORLD_INDEX],
      bucket_last[GBUFFER_SKINNED_INDEX], bucket_avg[GBUFFER_SKINNED_INDEX],
      bucket_last[TRANSPARENT_WATER_INDEX], bucket_avg[TRANSPARENT_WATER_INDEX], bucket_last[OTHER_INDEX],
      bucket_avg[OTHER_INDEX], disjoint_skipped);
  {
    const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
    falcom_opt::g_opt_snapshot.timer_section = section;
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  std::array<FrameSlot, SLOT_COUNT> old_slots = {};
  {
    const std::unique_lock lock(g_state.mutex);
    old_slots = g_state.slots;
    for (auto& slot : g_state.slots) slot = FrameSlot{};
    g_state.write_slot = 0u;
    g_state.frame_open = false;
    g_state.frame_suppressed = false;
    g_state.queries_failed = false;
    g_state.current_bucket = PassBucket::NONE;
    g_state.has_seen_gbuffer_this_frame = false;
  }
  for (auto& slot : old_slots) {
    if (slot.disjoint != nullptr) slot.disjoint->Release();
    if (slot.frame_start != nullptr) slot.frame_start->Release();
    if (slot.frame_end != nullptr) slot.frame_end->Release();
    for (auto* query : slot.transition_queries) {
      if (query != nullptr) query->Release();
    }
  }
}

}  // namespace falcom_opt::timer
