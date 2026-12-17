#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/hash.hpp"
#include "../../../utils/pipeline.hpp"
#include "./opt_report.hpp"

namespace falcom_opt::timer {

inline constexpr uint32_t SLOT_COUNT = 4u;
inline constexpr uint32_t MAX_TRANSITIONS = 256u;
inline constexpr size_t TOP_OTHER_PASS_COUNT = 15u;
inline constexpr double EMA_ALPHA = 0.05;
inline constexpr double BENCHMARK_DURATION_SEC = 15.0;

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

struct ClassifiedPipeline {
  bool is_compute = false;
  uint32_t hash = 0u;
};

struct ActiveShaders {
  uint32_t ps_hash = 0u;
  uint32_t cs_hash = 0u;
};

struct PipelineState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ClassifiedPipeline> classified;
  std::unordered_map<uint64_t, ActiveShaders> active;
};

inline PipelineState g_pipeline_state;

struct OtherPassEntry {
  bool is_dispatch = false;
  uint32_t hash = 0u;
  uint16_t vp_w = 0u;
  uint16_t vp_h = 0u;
  double ms = 0.0;
  uint32_t spans = 0u;
};

struct OtherPassKey {
  uint32_t hash = 0u;
  uint16_t vp_w = 0u;
  uint16_t vp_h = 0u;
  bool is_dispatch = false;

  bool operator==(const OtherPassKey& other) const {
    return hash == other.hash && vp_w == other.vp_w && vp_h == other.vp_h
        && is_dispatch == other.is_dispatch;
  }
};

struct OtherPassKeyHash {
  size_t operator()(const OtherPassKey& key) const {
    uint64_t packed = (static_cast<uint64_t>(key.hash) << 32u)
        | (static_cast<uint64_t>(key.vp_w) << 16u) | static_cast<uint64_t>(key.vp_h);
    packed ^= static_cast<uint64_t>(key.is_dispatch) * 0x9E3779B97F4A7C15ull;
    return static_cast<size_t>(packed ^ (packed >> 32u));
  }
};

struct OtherPassStats {
  double ms = 0.0;
  uint32_t spans = 0u;
};

struct FrameSlot {
  ID3D11Query* disjoint = nullptr;
  ID3D11Query* frame_start = nullptr;
  ID3D11Query* frame_end = nullptr;
  std::array<ID3D11Query*, MAX_TRANSITIONS> transition_queries = {};
  std::array<PassBucket, MAX_TRANSITIONS> transition_buckets = {};
  std::array<uint32_t, MAX_TRANSITIONS> transition_hashes = {};
  std::array<uint8_t, MAX_TRANSITIONS> transition_is_dispatch = {};
  std::array<uint16_t, MAX_TRANSITIONS> transition_vp_w = {};
  std::array<uint16_t, MAX_TRANSITIONS> transition_vp_h = {};
  uint32_t transition_count = 0u;
  uint32_t transition_overflow = 0u;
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
  uint32_t current_shader_hash = 0u;
  bool current_is_dispatch = false;
  bool has_seen_gbuffer_this_frame = false;
  double frame_gpu_last_ms = 0.0;
  double frame_gpu_avg_ms = 0.0;
  bool has_gpu_sample = false;
  std::array<double, BUCKET_COUNT> bucket_gpu_last_ms = {};
  std::array<double, BUCKET_COUNT> bucket_gpu_avg_ms = {};
  std::array<bool, BUCKET_COUNT> bucket_has_sample = {};
  std::vector<OtherPassEntry> top_other;
  uint32_t last_transitions_used = 0u;
  uint32_t last_transitions_overflow = 0u;
  uint64_t disjoint_skipped = 0u;
  LARGE_INTEGER last_present_qpc = {};
  bool has_last_present = false;
  double frame_cpu_last_ms = 0.0;
  double frame_cpu_avg_ms = 0.0;
  bool has_cpu_sample = false;
};

inline TimerState g_state;

struct BenchmarkResult {
  bool valid = false;
  uint32_t cpu_frames = 0u;
  uint32_t gpu_frames = 0u;
  double duration_sec = 0.0;
  double cpu_mean_ms = 0.0;
  double cpu_median_ms = 0.0;
  double cpu_p95_ms = 0.0;
  double cpu_p99_ms = 0.0;
  double gpu_mean_ms = 0.0;
  double gpu_median_ms = 0.0;
  double gpu_p95_ms = 0.0;
  double gpu_p99_ms = 0.0;
  double avg_fps = 0.0;
  double low1_fps = 0.0;
};

struct BenchmarkState {
  mutable std::shared_mutex mutex;
  bool active = false;
  bool has_result = false;
  uint64_t start_qpc = 0u;
  uint64_t qpc_freq = 0u;
  double elapsed_sec = 0.0;
  std::vector<double> cpu_ms_samples;
  std::vector<double> gpu_ms_samples;
  BenchmarkResult result;
};

inline BenchmarkState g_benchmark;

inline void StartBenchmark15s() {
  LARGE_INTEGER start_qpc = {};
  LARGE_INTEGER qpc_freq = {};
  QueryPerformanceCounter(&start_qpc);
  QueryPerformanceFrequency(&qpc_freq);
  const std::unique_lock lock(g_benchmark.mutex);
  g_benchmark.active = true;
  g_benchmark.has_result = false;
  g_benchmark.start_qpc = static_cast<uint64_t>(start_qpc.QuadPart);
  g_benchmark.qpc_freq = static_cast<uint64_t>(qpc_freq.QuadPart);
  g_benchmark.elapsed_sec = 0.0;
  g_benchmark.cpu_ms_samples.clear();
  g_benchmark.gpu_ms_samples.clear();
  g_benchmark.cpu_ms_samples.reserve(4096u);
  g_benchmark.gpu_ms_samples.reserve(4096u);
  g_benchmark.result = {};
}

inline void CancelBenchmark15s() {
  const std::unique_lock lock(g_benchmark.mutex);
  if (g_benchmark.active) {
    g_benchmark.active = false;
  }
}

inline void GetBenchmarkUiState(bool* out_active, float* out_progress, double* out_elapsed_sec,
                                BenchmarkResult* out_result) {
  const std::shared_lock lock(g_benchmark.mutex);
  if (out_active != nullptr) {
    *out_active = g_benchmark.active;
  }
  if (out_progress != nullptr) {
    *out_progress =
        static_cast<float>(std::clamp(g_benchmark.elapsed_sec / BENCHMARK_DURATION_SEC, 0.0, 1.0));
  }
  if (out_elapsed_sec != nullptr) {
    *out_elapsed_sec = g_benchmark.elapsed_sec;
  }
  if (out_result != nullptr) {
    *out_result = g_benchmark.result;
  }
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  // D3D11 input layouts arrive as pipelines carrying vertex shader bytecode; they are never bound as shaders.
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    const bool is_pixel = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader;
    const bool is_compute = subobject.type == reshade::api::pipeline_subobject_type::compute_shader;
    if ((!is_pixel && !is_compute) || subobject.count == 0u || subobject.data == nullptr) continue;
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(
        static_cast<const uint8_t*>(desc->code), desc->code_size);
    const std::unique_lock lock(g_pipeline_state.mutex);
    g_pipeline_state.classified.insert_or_assign(
        info->pipeline.handle, ClassifiedPipeline{.is_compute = is_compute, .hash = shader_hash});
    break;
  }
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  const std::unique_lock lock(g_pipeline_state.mutex);
  g_pipeline_state.classified.erase(pipeline.handle);
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  if (cmd_list == nullptr) return;
  const bool bind_pixel = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) != 0u;
  const bool bind_compute = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::compute_shader) != 0u;
  if (!bind_pixel && !bind_compute) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_pipeline_state.mutex);
  auto& active = g_pipeline_state.active[native_key];
  uint32_t shader_hash = 0u;
  if (pipeline.handle != 0u) {
    if (const auto it = g_pipeline_state.classified.find(pipeline.handle);
        it != g_pipeline_state.classified.end()) {
      shader_hash = it->second.hash;
    }
  }
  if (bind_pixel) active.ps_hash = shader_hash;
  if (bind_compute) active.cs_hash = shader_hash;
}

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
      slot.transition_overflow = 0u;
      g_state.current_bucket = PassBucket::NONE;
      g_state.current_shader_hash = 0u;
      g_state.current_is_dispatch = false;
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

  const uint64_t native_key = cmd_list->get_native();
  uint32_t shader_hash = 0u;
  {
    const std::shared_lock lock(g_pipeline_state.mutex);
    if (const auto it = g_pipeline_state.active.find(native_key); it != g_pipeline_state.active.end()) {
      shader_hash = is_dispatch ? it->second.cs_hash : it->second.ps_hash;
    }
  }

  ID3D11Query* transition_query = nullptr;
  bool needs_viewport = false;
  uint32_t viewport_slot_index = 0u;
  uint32_t viewport_transition_index = 0u;
  {
    const std::unique_lock lock(g_state.mutex);
    auto& slot = g_state.slots[g_state.write_slot];
    if (bucket == PassBucket::GBUFFER_WORLD || bucket == PassBucket::GBUFFER_SKINNED) {
      g_state.has_seen_gbuffer_this_frame = true;
    }
    const bool transition = bucket != g_state.current_bucket
        || (bucket == PassBucket::OTHER
            && (shader_hash != g_state.current_shader_hash || is_dispatch != g_state.current_is_dispatch));
    if (transition) {
      if (slot.transition_count < MAX_TRANSITIONS) {
        const uint32_t index = slot.transition_count;
        transition_query = slot.transition_queries[index];
        slot.transition_buckets[index] = bucket;
        slot.transition_hashes[index] = shader_hash;
        slot.transition_is_dispatch[index] = is_dispatch ? 1u : 0u;
        slot.transition_vp_w[index] = 0u;
        slot.transition_vp_h[index] = 0u;
        slot.transition_count += 1u;
        if (bucket == PassBucket::OTHER && !is_dispatch) {
          needs_viewport = true;
          viewport_slot_index = g_state.write_slot;
          viewport_transition_index = index;
        }
      } else {
        slot.transition_overflow += 1u;
      }
      g_state.current_bucket = bucket;
      g_state.current_shader_hash = shader_hash;
      g_state.current_is_dispatch = is_dispatch;
    }
  }
  if (needs_viewport) {
    UINT viewport_count = 1u;
    D3D11_VIEWPORT viewport = {};
    ctx->RSGetViewports(&viewport_count, &viewport);
    uint16_t viewport_width = 0u;
    uint16_t viewport_height = 0u;
    if (viewport_count >= 1u && viewport.Width > 0.f && viewport.Height > 0.f) {
      viewport_width = static_cast<uint16_t>(viewport.Width);
      viewport_height = static_cast<uint16_t>(viewport.Height);
    }
    const std::unique_lock lock(g_state.mutex);
    auto& slot = g_state.slots[viewport_slot_index];
    slot.transition_vp_w[viewport_transition_index] = viewport_width;
    slot.transition_vp_h[viewport_transition_index] = viewport_height;
  }
  if (transition_query != nullptr) ctx->End(transition_query);
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t /*instance_count*/,
                   uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return false;
  ObservePass(cmd_list, false, false, false, vertex_count);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t /*index_count*/,
                          uint32_t /*instance_count*/, uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return false;
  ObservePass(cmd_list, false, true, false, 0u);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource /*buffer*/, uint64_t /*offset*/,
                                     uint32_t /*draw_count*/, uint32_t /*stride*/) {
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return false;
  if (type == reshade::api::indirect_command::draw || type == reshade::api::indirect_command::draw_indexed) {
    ObservePass(cmd_list, false, type == reshade::api::indirect_command::draw_indexed, true, 0u);
  } else {
    ObservePass(cmd_list, true, false, false, 0u);
  }
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t /*group_count_x*/, uint32_t /*group_count_y*/,
                       uint32_t /*group_count_z*/) {
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return false;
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
  bool has_present_cpu_ms = false;
  double present_cpu_ms = 0.0;
  {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.has_last_present && qpc_frequency.QuadPart > 0
        && qpc_now.QuadPart >= g_state.last_present_qpc.QuadPart) {
      const double cpu_ms = static_cast<double>(qpc_now.QuadPart - g_state.last_present_qpc.QuadPart) * 1000.0
          / static_cast<double>(qpc_frequency.QuadPart);
      g_state.frame_cpu_last_ms = cpu_ms;
      present_cpu_ms = cpu_ms;
      has_present_cpu_ms = true;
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
    bool benchmark_active = false;
    {
      const std::shared_lock lock(g_benchmark.mutex);
      benchmark_active = g_benchmark.active;
    }
    if (benchmark_active) {
      CancelBenchmark15s();
      const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
      falcom_opt::g_opt_snapshot.benchmark_section.clear();
    }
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
        slot.transition_overflow = 0u;
        slot.pending = true;
        g_state.frame_open = false;
        g_state.current_bucket = PassBucket::NONE;
        g_state.current_shader_hash = 0u;
        g_state.current_is_dispatch = false;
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

  {
    const std::unique_lock lock(g_benchmark.mutex);
    if (g_benchmark.active && has_present_cpu_ms) {
      g_benchmark.cpu_ms_samples.push_back(present_cpu_ms);
    }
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
      g_state.current_shader_hash = 0u;
      g_state.current_is_dispatch = false;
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
    std::vector<OtherPassEntry> top_other;
    uint32_t transitions_used = 0u;
    uint32_t transitions_overflow = 0u;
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
        transitions_used = transition_count;
        transitions_overflow = local.transition_overflow;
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
          std::unordered_map<OtherPassKey, OtherPassStats, OtherPassKeyHash> other_passes;
          for (uint32_t i = 0u; i < transition_count; ++i) {
            const UINT64 next_ts = (i + 1u < transition_count) ? stamps[i + 1u] : end_ts;
            if (next_ts < stamps[i]) continue;
            const PassBucket bucket = local.transition_buckets[i];
            if (bucket == PassBucket::NONE || bucket == PassBucket::COUNT) continue;
            const double duration_ms = static_cast<double>(next_ts - stamps[i]) * 1000.0
                / static_cast<double>(disjoint_data.Frequency);
            bucket_ms[static_cast<size_t>(bucket)] += duration_ms;
            if (bucket == PassBucket::OTHER) {
              auto& aggregate = other_passes[OtherPassKey{
                  .hash = local.transition_hashes[i],
                  .vp_w = local.transition_vp_w[i],
                  .vp_h = local.transition_vp_h[i],
                  .is_dispatch = local.transition_is_dispatch[i] != 0u,
              }];
              aggregate.ms += duration_ms;
              aggregate.spans += 1u;
            }
          }
          top_other.reserve(other_passes.size());
          for (const auto& [key, aggregate] : other_passes) {
            top_other.push_back(OtherPassEntry{
                .is_dispatch = key.is_dispatch,
                .hash = key.hash,
                .vp_w = key.vp_w,
                .vp_h = key.vp_h,
                .ms = aggregate.ms,
                .spans = aggregate.spans,
            });
          }
          std::sort(top_other.begin(), top_other.end(),
                    [](const OtherPassEntry& left, const OtherPassEntry& right) { return left.ms > right.ms; });
          if (top_other.size() > TOP_OTHER_PASS_COUNT) top_other.resize(TOP_OTHER_PASS_COUNT);
        }
      }
    }
    {
      const std::unique_lock lock(g_state.mutex);
      auto& slot = g_state.slots[slot_index];
      slot.pending = false;
      slot.transition_count = 0u;
      slot.transition_overflow = 0u;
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
        g_state.top_other = top_other;
        g_state.last_transitions_used = transitions_used;
        g_state.last_transitions_overflow = transitions_overflow;
      } else {
        g_state.disjoint_skipped += 1u;
      }
    }
    if (valid) {
      const std::unique_lock lock(g_benchmark.mutex);
      if (g_benchmark.active) {
        g_benchmark.gpu_ms_samples.push_back(frame_gpu_ms);
      }
    }
  }

  double frame_gpu_last = 0.0;
  double frame_gpu_avg = 0.0;
  double frame_cpu_last = 0.0;
  double frame_cpu_avg = 0.0;
  std::array<double, BUCKET_COUNT> bucket_last = {};
  std::array<double, BUCKET_COUNT> bucket_avg = {};
  std::vector<OtherPassEntry> top_other;
  uint32_t transitions_used = 0u;
  uint32_t transitions_overflow = 0u;
  uint64_t disjoint_skipped = 0u;
  {
    const std::shared_lock lock(g_state.mutex);
    frame_gpu_last = g_state.frame_gpu_last_ms;
    frame_gpu_avg = g_state.frame_gpu_avg_ms;
    frame_cpu_last = g_state.frame_cpu_last_ms;
    frame_cpu_avg = g_state.frame_cpu_avg_ms;
    bucket_last = g_state.bucket_gpu_last_ms;
    bucket_avg = g_state.bucket_gpu_avg_ms;
    top_other = g_state.top_other;
    transitions_used = g_state.last_transitions_used;
    transitions_overflow = g_state.last_transitions_overflow;
    disjoint_skipped = g_state.disjoint_skipped;
  }
  constexpr size_t SHADOWS_INDEX = static_cast<size_t>(PassBucket::SHADOWS);
  constexpr size_t GBUFFER_WORLD_INDEX = static_cast<size_t>(PassBucket::GBUFFER_WORLD);
  constexpr size_t GBUFFER_SKINNED_INDEX = static_cast<size_t>(PassBucket::GBUFFER_SKINNED);
  constexpr size_t TRANSPARENT_WATER_INDEX = static_cast<size_t>(PassBucket::TRANSPARENT_WATER);
  constexpr size_t OTHER_INDEX = static_cast<size_t>(PassBucket::OTHER);
  std::string section = std::format(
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
  section += std::format("\ntransitions: used={}/{} overflow={}\ntop_other_passes:", transitions_used,
                         MAX_TRANSITIONS, transitions_overflow);
  for (size_t index = 0u; index < top_other.size(); ++index) {
    const auto& entry = top_other[index];
    section += std::format("\n  {}. {} 0x{:08X} {}x{} : {:.3f} ms ({} spans)", index + 1u,
                           (entry.is_dispatch ? "CS" : "PS"), entry.hash, entry.vp_w, entry.vp_h, entry.ms,
                           entry.spans);
  }
  {
    const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
    falcom_opt::g_opt_snapshot.timer_section = section;
  }

  std::string benchmark_section;
  {
    const std::unique_lock lock(g_benchmark.mutex);
    if (g_benchmark.active) {
      const uint64_t now_qpc = static_cast<uint64_t>(qpc_now.QuadPart);
      if (g_benchmark.qpc_freq > 0u && now_qpc >= g_benchmark.start_qpc) {
        g_benchmark.elapsed_sec =
            static_cast<double>(now_qpc - g_benchmark.start_qpc) / static_cast<double>(g_benchmark.qpc_freq);
      }
      if (g_benchmark.elapsed_sec >= BENCHMARK_DURATION_SEC) {
        const auto compute_stats = [](const std::vector<double>& samples, double* mean_ms, double* median_ms,
                                      double* p95_ms, double* p99_ms) {
          if (samples.empty()) return;
          double sum = 0.0;
          for (const double sample : samples) {
            sum += sample;
          }
          *mean_ms = sum / static_cast<double>(samples.size());
          std::vector<double> sorted = samples;
          std::sort(sorted.begin(), sorted.end());
          const auto percentile = [&sorted](double fraction) {
            const size_t index = static_cast<size_t>(fraction * static_cast<double>(sorted.size() - 1u));
            return sorted[std::min(index, sorted.size() - 1u)];
          };
          *median_ms = percentile(0.5);
          *p95_ms = percentile(0.95);
          *p99_ms = percentile(0.99);
        };
        g_benchmark.active = false;
        g_benchmark.has_result = true;
        BenchmarkResult& result = g_benchmark.result;
        result = {};
        result.valid = true;
        result.cpu_frames = static_cast<uint32_t>(g_benchmark.cpu_ms_samples.size());
        result.gpu_frames = static_cast<uint32_t>(g_benchmark.gpu_ms_samples.size());
        result.duration_sec = g_benchmark.elapsed_sec;
        compute_stats(g_benchmark.cpu_ms_samples, &result.cpu_mean_ms, &result.cpu_median_ms, &result.cpu_p95_ms,
                      &result.cpu_p99_ms);
        compute_stats(g_benchmark.gpu_ms_samples, &result.gpu_mean_ms, &result.gpu_median_ms, &result.gpu_p95_ms,
                      &result.gpu_p99_ms);
        result.avg_fps = (result.cpu_mean_ms > 0.0) ? (1000.0 / result.cpu_mean_ms) : 0.0;
        result.low1_fps = (result.cpu_p99_ms > 0.0) ? (1000.0 / result.cpu_p99_ms) : 0.0;
        benchmark_section = std::format(
            "[benchmark_15s]\n"
            "duration_sec: {:.2} | frames: cpu={} gpu={}\n"
            "fps: avg={:.1f} | 1%_low={:.1f}\n"
            "cpu_ms: mean={:.3f} median={:.3f} p95={:.3f} p99={:.3f}\n"
            "gpu_ms: mean={:.3f} median={:.3f} p95={:.3f} p99={:.3f}",
            result.duration_sec, result.cpu_frames, result.gpu_frames, result.avg_fps, result.low1_fps,
            result.cpu_mean_ms, result.cpu_median_ms, result.cpu_p95_ms, result.cpu_p99_ms, result.gpu_mean_ms,
            result.gpu_median_ms, result.gpu_p95_ms, result.gpu_p99_ms);
      }
    }
  }
  if (!benchmark_section.empty()) {
    const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
    falcom_opt::g_opt_snapshot.benchmark_section = benchmark_section;
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  CancelBenchmark15s();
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
    g_state.current_shader_hash = 0u;
    g_state.current_is_dispatch = false;
    g_state.has_seen_gbuffer_this_frame = false;
    g_state.top_other.clear();
    g_state.last_transitions_used = 0u;
    g_state.last_transitions_overflow = 0u;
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
