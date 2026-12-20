#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>
#include <d3d12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <include/reshade.hpp>
#include <tracy/Tracy.hpp>

#include "../../utils/format.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/log.hpp"

namespace fate_extra::profiling {

using namespace reshade::api;

inline constexpr uint32_t GPU_SLOT_COUNT = 8192u;
inline constexpr uint32_t GPU_QUERY_COUNT = GPU_SLOT_COUNT * 2u;
inline constexpr uint32_t GPU_READBACK_DELAY = 8u;
inline constexpr double FRAME_AVERAGE_WEIGHT = 1.0 / 60.0;

struct FrameStats {
  uint64_t pipelines = 0u;
  double pipeline_ms = 0.0;
  uint64_t resources = 0u;
  uint64_t resource_bytes = 0u;
  uint64_t command_lists = 0u;
  uint64_t bones_copied = 0u;
  uint64_t bone_copies = 0u;
  uint64_t render_target_waits_skipped = 0u;
  uint64_t render_target_tidy_waits_skipped = 0u;
  uint64_t render_thread_stops = 0u;
  uint64_t render_thread_stops_skipped = 0u;
  double render_thread_stop_ms = 0.0;
  double previous_stop_wait_ms = 0.0;
  double resource_cleanup_ms = 0.0;
  uint64_t material_updates = 0u;
  uint64_t material_updates_reused = 0u;
  uint64_t material_updates_redone = 0u;
  uint64_t material_updates_check_failed = 0u;
  double material_update_ms = 0.0;
  double material_update_check_ms = 0.0;
  uint64_t material_updates_first_time = 0u;
  uint64_t material_updates_repeated = 0u;
  double material_update_repeated_ms = 0.0;
  uint64_t material_updates_unchanged = 0u;
  uint64_t buffer_view_updates = 0u;
  uint64_t buffer_view_updates_fast = 0u;
  uint64_t buffer_view_updates_check_failed = 0u;
  double buffer_view_update_ms = 0.0;
  uint64_t upload_pools_created = 0u;
  uint64_t lighting_textures_pooled = 0u;
  uint64_t lighting_textures_not_pooled = 0u;
  uint64_t object_updates = 0u;
  uint64_t object_updates_identical = 0u;
  uint64_t object_updates_same_place = 0u;
  uint64_t object_updates_skipped = 0u;
  uint64_t object_updates_identical_kept = 0u;
  uint64_t bounds_inside_5 = 0u;
  uint64_t bounds_inside_10 = 0u;
  uint64_t bounds_inside_20 = 0u;
  uint64_t feedback_buffers_created = 0u;
  uint64_t feedback_buffers_reused = 0u;
  uint64_t hair_shadow_views = 0u;
  uint64_t hair_shadow_views_empty = 0u;
  uint64_t hair_shadow_views_hidden = 0u;
  uint64_t hair_shadow_meshes = 0u;
  double unchanged_work_count_ms = 0.0;
  double object_update_hook_ms = 0.0;
};

struct FrameStatsState {
  std::shared_mutex mutex;
  FrameStats values = {};
  std::unordered_set<const void*> material_update_caches;
};
inline FrameStatsState frame_stats;

struct CommandListState {
  int32_t slot = -1;
  bool fresh = false;
  bool in_render_pass = false;
};

enum class GpuSlotState : uint8_t {
  FREE,
  RECORDING,
  CLOSED,
  PENDING,
};

struct GpuState {
  std::shared_mutex mutex;
  std::unordered_map<command_list*, CommandListState> lists;
  std::array<GpuSlotState, GPU_SLOT_COUNT> slot_states = {};
  std::array<std::vector<uint32_t>, GPU_READBACK_DELAY> pending_frames = {};
  std::vector<uint32_t> current_frame_slots;
  ID3D12QueryHeap* query_heap = nullptr;
  ID3D12Resource* readback_buffer = nullptr;
  uint64_t* readback_data = nullptr;
  uint64_t timestamp_frequency = 0u;
  uint64_t present_count = 0u;
  uint32_t next_slot = 0u;
};
inline GpuState gpu_state;

inline std::atomic_bool profiler_started = false;
inline std::atomic<device*> owner_device = nullptr;
inline std::atomic<uint64_t> list_epoch = 0u;

struct RecordedListCache {
  command_list* list = nullptr;
  uint64_t epoch = 0u;
};
inline thread_local RecordedListCache recorded_list_cache;

inline std::chrono::steady_clock::time_point last_present_time = {};
inline bool has_last_present = false;
inline double average_frame_ms = 0.0;

enum class ZoneKind : size_t {
  PIPELINE = 0,
  RESOURCE = 1,
  PRESENT = 2,
};

inline constexpr tracy::SourceLocationData PIPELINE_ZONE_SOURCE = {
    "CreatePipeline", "OnCreatePipeline", __FILE__, static_cast<uint32_t>(__LINE__), 0};
inline constexpr tracy::SourceLocationData RESOURCE_ZONE_SOURCE = {
    "CreateResource", "OnCreateResource", __FILE__, static_cast<uint32_t>(__LINE__), 0};
inline constexpr tracy::SourceLocationData PRESENT_ZONE_SOURCE = {
    "Present", "OnPresent", __FILE__, static_cast<uint32_t>(__LINE__), 0};

struct ThreadZoneState {
  std::array<std::optional<tracy::ScopedZone>, 3> zones = {};
  std::array<std::chrono::steady_clock::time_point, 3> started_at = {};
  std::array<ZoneKind, 3> order = {};
  size_t order_count = 0u;
};
inline thread_local ThreadZoneState thread_zone_state;

inline double EndZone(ZoneKind kind) {
  auto& state = thread_zone_state;
  const auto index = static_cast<size_t>(kind);
  size_t open_index = state.order_count;
  for (size_t i = 0; i < state.order_count; ++i) {
    if (state.order[i] == kind) {
      open_index = i;
      break;
    }
  }
  if (open_index == state.order_count) return 0.0;
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - state.started_at[index]).count();
  for (size_t i = state.order_count; i > open_index; --i) {
    state.zones[static_cast<size_t>(state.order[i - 1])].reset();
  }
  state.zones[index].reset();
  state.order_count = open_index;
  return elapsed_ms;
}

inline void CloseAllZones() {
  auto& state = thread_zone_state;
  while (state.order_count > 0u) {
    --state.order_count;
    state.zones[static_cast<size_t>(state.order[state.order_count])].reset();
  }
}

inline void BeginZone(ZoneKind kind, std::string_view text = {}) {
  EndZone(kind);
  auto& state = thread_zone_state;
  const auto index = static_cast<size_t>(kind);
  const tracy::SourceLocationData* source = nullptr;
  int32_t depth = 0;
  switch (kind) {
    case ZoneKind::PIPELINE:
      source = &PIPELINE_ZONE_SOURCE;
      depth = 32;
      break;
    case ZoneKind::RESOURCE:
      source = &RESOURCE_ZONE_SOURCE;
      depth = 24;
      break;
    case ZoneKind::PRESENT:
      source = &PRESENT_ZONE_SOURCE;
      depth = 0;
      break;
  }
  state.zones[index].emplace(source, depth, true);
  if (!text.empty()) {
    state.zones[index]->Text(text.data(), text.size());
  }
  state.started_at[index] = std::chrono::steady_clock::now();
  state.order[state.order_count++] = kind;
}

inline void OnInitSwapchain(swapchain* chain, bool /*resize*/) {
  if (chain == nullptr || profiler_started.load(std::memory_order_acquire)) return;
  auto* dev = chain->get_device();
  if (dev == nullptr || dev->get_api() != device_api::d3d12) return;

  char existing_symbol_path[32768] = {};
  const DWORD existing_length = GetEnvironmentVariableA(
      "_NT_SYMBOL_PATH", existing_symbol_path, static_cast<DWORD>(sizeof(existing_symbol_path)));
  std::string symbol_path = "E:\\Falcom Engine Slop Fix\\Tracy\\pdbs\\fate_extra";
  if (existing_length > 0u && existing_length < static_cast<DWORD>(sizeof(existing_symbol_path))) {
    symbol_path.push_back(';');
    symbol_path.append(existing_symbol_path, existing_length);
  }
  SetEnvironmentVariableA("_NT_SYMBOL_PATH", symbol_path.c_str());

  tracy::StartupProfiler();

  ID3D12QueryHeap* query_heap = nullptr;
  ID3D12Resource* readback_buffer = nullptr;
  uint64_t* readback_data = nullptr;
  auto* native_device = reinterpret_cast<ID3D12Device*>(dev->get_native());
  if (native_device != nullptr) {
    D3D12_QUERY_HEAP_DESC query_heap_desc = {};
    query_heap_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    query_heap_desc.Count = GPU_QUERY_COUNT;
    if (SUCCEEDED(native_device->CreateQueryHeap(&query_heap_desc, IID_PPV_ARGS(&query_heap)))) {
      D3D12_HEAP_PROPERTIES heap_properties = {};
      heap_properties.Type = D3D12_HEAP_TYPE_READBACK;
      heap_properties.CreationNodeMask = 1u;
      heap_properties.VisibleNodeMask = 1u;
      D3D12_RESOURCE_DESC buffer_desc = {};
      buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
      buffer_desc.Width = static_cast<UINT64>(GPU_QUERY_COUNT) * sizeof(UINT64);
      buffer_desc.Height = 1u;
      buffer_desc.DepthOrArraySize = 1u;
      buffer_desc.MipLevels = 1u;
      buffer_desc.Format = DXGI_FORMAT_UNKNOWN;
      buffer_desc.SampleDesc.Count = 1u;
      buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      if (SUCCEEDED(native_device->CreateCommittedResource(
              &heap_properties, D3D12_HEAP_FLAG_NONE, &buffer_desc, D3D12_RESOURCE_STATE_COPY_DEST,
              nullptr, IID_PPV_ARGS(&readback_buffer)))) {
        void* mapped = nullptr;
        const D3D12_RANGE read_range = {0, static_cast<SIZE_T>(buffer_desc.Width)};
        if (SUCCEEDED(readback_buffer->Map(0, &read_range, &mapped))) {
          readback_data = static_cast<uint64_t*>(mapped);
        } else {
          readback_buffer->Release();
          readback_buffer = nullptr;
        }
      }
      if (readback_buffer == nullptr) {
        query_heap->Release();
        query_heap = nullptr;
      }
    }
  }
  {
    const std::unique_lock lock(gpu_state.mutex);
    gpu_state.query_heap = query_heap;
    gpu_state.readback_buffer = readback_buffer;
    gpu_state.readback_data = readback_data;
    gpu_state.timestamp_frequency = 0u;
    gpu_state.present_count = 0u;
    gpu_state.next_slot = 0u;
    gpu_state.lists.clear();
    gpu_state.current_frame_slots.clear();
    for (auto& batch : gpu_state.pending_frames) {
      batch.clear();
    }
    gpu_state.slot_states.fill(GpuSlotState::FREE);
    list_epoch.fetch_add(1u, std::memory_order_release);
    owner_device.store(dev, std::memory_order_release);
  }
  if (query_heap == nullptr || readback_buffer == nullptr) {
    renodx::utils::log::w("fate-extra profiling: GPU timestamp query setup failed.");
  }
  profiler_started.store(true, std::memory_order_release);
}

inline void OnDestroyDevice(device* dev) {
  if (dev == nullptr || dev != owner_device.load(std::memory_order_acquire)) return;
  ID3D12QueryHeap* query_heap = nullptr;
  ID3D12Resource* readback_buffer = nullptr;
  uint64_t* readback_data = nullptr;
  {
    const std::unique_lock lock(gpu_state.mutex);
    query_heap = gpu_state.query_heap;
    readback_buffer = gpu_state.readback_buffer;
    readback_data = gpu_state.readback_data;
    gpu_state.query_heap = nullptr;
    gpu_state.readback_buffer = nullptr;
    gpu_state.readback_data = nullptr;
    gpu_state.timestamp_frequency = 0u;
    gpu_state.present_count = 0u;
    gpu_state.next_slot = 0u;
    gpu_state.lists.clear();
    gpu_state.current_frame_slots.clear();
    for (auto& batch : gpu_state.pending_frames) {
      batch.clear();
    }
    gpu_state.slot_states.fill(GpuSlotState::FREE);
    list_epoch.fetch_add(1u, std::memory_order_release);
    owner_device.store(nullptr, std::memory_order_release);
  }
  if (readback_buffer != nullptr) {
    if (readback_data != nullptr) {
      readback_buffer->Unmap(0, nullptr);
    }
    readback_buffer->Release();
  }
  if (query_heap != nullptr) {
    query_heap->Release();
  }
}

inline void Shutdown() {
  if (!profiler_started.load(std::memory_order_acquire)) return;
  CloseAllZones();
  profiler_started.store(false, std::memory_order_release);
  tracy::ShutdownProfiler();
}

inline bool OnCreatePipeline(device* /*dev*/, pipeline_layout /*layout*/,
                             uint32_t subobject_count, const pipeline_subobject* subobjects) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return false;
  const char* kind = "graphics";
  const shader_desc* shader = nullptr;
  if (subobjects != nullptr) {
    for (uint32_t i = 0u; i < subobject_count; ++i) {
      const auto& subobject = subobjects[i];
      if (subobject.count == 0u || subobject.data == nullptr) continue;
      if (subobject.type == pipeline_subobject_type::compute_shader) {
        kind = "compute";
        shader = static_cast<const shader_desc*>(subobject.data);
        break;
      }
      if (subobject.type == pipeline_subobject_type::pixel_shader) {
        shader = static_cast<const shader_desc*>(subobject.data);
      } else if (shader == nullptr
                 && (subobject.type == pipeline_subobject_type::vertex_shader
                     || subobject.type == pipeline_subobject_type::hull_shader
                     || subobject.type == pipeline_subobject_type::domain_shader
                     || subobject.type == pipeline_subobject_type::geometry_shader
                     || subobject.type == pipeline_subobject_type::amplification_shader
                     || subobject.type == pipeline_subobject_type::mesh_shader)) {
        shader = static_cast<const shader_desc*>(subobject.data);
      }
    }
  }
  std::string text = kind;
  if (shader != nullptr && shader->code != nullptr && shader->code_size != 0u) {
    const uint32_t crc32 = renodx::utils::hash::ComputeCRC32(
        static_cast<const uint8_t*>(shader->code), shader->code_size);
    text = std::format("{} 0x{:08x}", kind, crc32);
  }
  BeginZone(ZoneKind::PIPELINE, text);
  return false;
}

inline bool OnCreateResource(device* /*dev*/, resource_desc& desc, subresource_data* /*initial_data*/,
                             resource_usage /*initial_state*/) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return false;
  std::ostringstream stream;
  if (desc.type == resource_type::buffer) {
    stream << "buffer " << desc.buffer.size << " bytes";
  } else {
    stream << desc.type << ' ' << desc.texture.width << 'x' << desc.texture.height << 'x'
           << desc.texture.depth_or_layers << ' ' << desc.texture.format;
  }
  BeginZone(ZoneKind::RESOURCE, stream.str());
  return false;
}

inline void OnInitPipeline(device* /*dev*/, pipeline_layout /*layout*/,
                           uint32_t /*subobject_count*/, const pipeline_subobject* /*subobjects*/,
                           pipeline /*pipeline*/) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  const double elapsed_ms = EndZone(ZoneKind::PIPELINE);
  const std::unique_lock lock(frame_stats.mutex);
  frame_stats.values.pipelines += 1u;
  frame_stats.values.pipeline_ms += elapsed_ms;
}

inline void OnInitResource(device* /*dev*/, const resource_desc& desc,
                           const subresource_data* /*initial_data*/, resource_usage /*initial_state*/,
                           resource /*res*/) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  EndZone(ZoneKind::RESOURCE);
  uint64_t bytes = 0u;
  if (desc.type == resource_type::buffer) {
    bytes = desc.buffer.size;
  } else if (desc.type != resource_type::unknown) {
    const uint32_t row_pitch = reshade::api::format_row_pitch(desc.texture.format, desc.texture.width);
    const uint32_t slice_pitch = reshade::api::format_slice_pitch(
        desc.texture.format, row_pitch, desc.texture.height);
    bytes = static_cast<uint64_t>(slice_pitch) * desc.texture.depth_or_layers * desc.texture.samples;
  }
  const std::unique_lock lock(frame_stats.mutex);
  frame_stats.values.resources += 1u;
  frame_stats.values.resource_bytes += bytes;
}

inline void MarkListFresh(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (list == nullptr || list->get_device() != owner_device.load(std::memory_order_acquire)) return;
  auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  if (native == nullptr || native->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
  const std::unique_lock lock(gpu_state.mutex);
  auto& entry = gpu_state.lists[list];
  if (entry.slot >= 0) {
    const auto slot_index = static_cast<uint32_t>(entry.slot);
    if (gpu_state.slot_states[slot_index] != GpuSlotState::PENDING) {
      gpu_state.slot_states[slot_index] = GpuSlotState::FREE;
    }
  }
  entry.slot = -1;
  entry.fresh = true;
  entry.in_render_pass = false;
  list_epoch.fetch_add(1u, std::memory_order_release);
}

inline void OnInitCommandList(command_list* list) {
  MarkListFresh(list);
}

inline void OnResetCommandList(command_list* list) {
  MarkListFresh(list);
}

inline void OnDestroyCommandList(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (list == nullptr) return;
  const std::unique_lock lock(gpu_state.mutex);
  const auto it = gpu_state.lists.find(list);
  if (it != gpu_state.lists.end()) {
    if (it->second.slot >= 0) {
      const auto slot_index = static_cast<uint32_t>(it->second.slot);
      if (gpu_state.slot_states[slot_index] != GpuSlotState::PENDING) {
        gpu_state.slot_states[slot_index] = GpuSlotState::FREE;
      }
    }
    gpu_state.lists.erase(it);
  }
  list_epoch.fetch_add(1u, std::memory_order_release);
}

inline void OnCommandRecorded(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (list == nullptr) return;
  if (recorded_list_cache.list == list
      && recorded_list_cache.epoch == list_epoch.load(std::memory_order_acquire)) {
    return;
  }
  auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  if (native == nullptr) return;
  {
    const std::shared_lock lock(gpu_state.mutex);
    const auto it = gpu_state.lists.find(list);
    if (it == gpu_state.lists.end() || !it->second.fresh) {
      recorded_list_cache = {.list = list, .epoch = list_epoch.load(std::memory_order_relaxed)};
      return;
    }
  }
  ID3D12QueryHeap* query_heap = nullptr;
  uint32_t slot = 0u;
  {
    const std::unique_lock lock(gpu_state.mutex);
    const uint64_t epoch = list_epoch.load(std::memory_order_relaxed);
    const auto it = gpu_state.lists.find(list);
    if (it == gpu_state.lists.end() || !it->second.fresh) {
      recorded_list_cache = {.list = list, .epoch = epoch};
      return;
    }
    auto& entry = it->second;
    entry.fresh = false;
    recorded_list_cache = {.list = list, .epoch = epoch};
    if (gpu_state.query_heap == nullptr || gpu_state.readback_buffer == nullptr
        || gpu_state.readback_data == nullptr) {
      return;
    }
    bool allocated = false;
    for (uint32_t attempt = 0u; attempt < GPU_SLOT_COUNT; ++attempt) {
      const uint32_t candidate = gpu_state.next_slot;
      gpu_state.next_slot = (candidate + 1u) % GPU_SLOT_COUNT;
      if (gpu_state.slot_states[candidate] == GpuSlotState::FREE) {
        gpu_state.slot_states[candidate] = GpuSlotState::RECORDING;
        entry.slot = static_cast<int32_t>(candidate);
        slot = candidate;
        query_heap = gpu_state.query_heap;
        allocated = true;
        break;
      }
    }
    if (!allocated) return;
  }
  native->EndQuery(query_heap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u);
}

inline void OnCloseCommandList(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (list == nullptr) return;
  auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  if (native == nullptr) return;
  ID3D12QueryHeap* query_heap = nullptr;
  ID3D12Resource* readback_buffer = nullptr;
  uint32_t slot = 0u;
  {
    const std::unique_lock lock(gpu_state.mutex);
    const auto it = gpu_state.lists.find(list);
    if (it == gpu_state.lists.end()) return;
    auto& entry = it->second;
    entry.fresh = false;
    const bool in_render_pass = entry.in_render_pass;
    entry.in_render_pass = false;
    if (entry.slot < 0) return;
    const auto slot_index = static_cast<uint32_t>(entry.slot);
    if (in_render_pass) {
      if (gpu_state.slot_states[slot_index] == GpuSlotState::RECORDING) {
        gpu_state.slot_states[slot_index] = GpuSlotState::FREE;
      }
      entry.slot = -1;
      return;
    }
    if (gpu_state.slot_states[slot_index] != GpuSlotState::RECORDING) return;
    if (gpu_state.query_heap == nullptr || gpu_state.readback_buffer == nullptr) {
      gpu_state.slot_states[slot_index] = GpuSlotState::FREE;
      entry.slot = -1;
      return;
    }
    gpu_state.slot_states[slot_index] = GpuSlotState::CLOSED;
    query_heap = gpu_state.query_heap;
    readback_buffer = gpu_state.readback_buffer;
    slot = slot_index;
  }
  native->EndQuery(query_heap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u + 1u);
  native->ResolveQueryData(query_heap, D3D12_QUERY_TYPE_TIMESTAMP, slot * 2u, 2u,
                           readback_buffer, static_cast<UINT64>(slot) * 2u * sizeof(UINT64));
}

inline void OnExecuteCommandList(command_queue* queue, command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  {
    const std::unique_lock lock(frame_stats.mutex);
    frame_stats.values.command_lists += 1u;
  }
  if (queue == nullptr || list == nullptr) return;
  if (queue->get_device() != owner_device.load(std::memory_order_acquire)) return;
  if (static_cast<uint32_t>(queue->get_type() & command_queue_type::graphics) == 0u) return;
  const uint64_t frequency = queue->get_timestamp_frequency();
  const std::unique_lock lock(gpu_state.mutex);
  const auto it = gpu_state.lists.find(list);
  if (it == gpu_state.lists.end()) return;
  auto& entry = it->second;
  if (entry.slot < 0) return;
  const auto slot_index = static_cast<uint32_t>(entry.slot);
  entry.slot = -1;
  if (gpu_state.slot_states[slot_index] != GpuSlotState::CLOSED) {
    if (gpu_state.slot_states[slot_index] == GpuSlotState::RECORDING) {
      gpu_state.slot_states[slot_index] = GpuSlotState::FREE;
    }
    return;
  }
  if (frequency != 0u && gpu_state.timestamp_frequency == 0u) {
    gpu_state.timestamp_frequency = frequency;
  }
  if (gpu_state.timestamp_frequency == 0u || gpu_state.readback_data == nullptr) {
    gpu_state.slot_states[slot_index] = GpuSlotState::FREE;
    return;
  }
  gpu_state.slot_states[slot_index] = GpuSlotState::PENDING;
  gpu_state.current_frame_slots.push_back(slot_index);
}

inline void OnPresent(command_queue* /*queue*/, swapchain* /*chain*/, const rect* /*source_rect*/,
                      const rect* /*dest_rect*/, uint32_t /*dirty_rect_count*/,
                      const rect* /*dirty_rects*/) {
  if (!profiler_started.load(std::memory_order_acquire)) return;
  if (!TracyIsConnected) {
    CloseAllZones();
    has_last_present = false;
    average_frame_ms = 0.0;
    const std::unique_lock lock(frame_stats.mutex);
    frame_stats.values = {};
    frame_stats.material_update_caches.clear();
    return;
  }
  CloseAllZones();
  BeginZone(ZoneKind::PRESENT);

  const auto now = std::chrono::steady_clock::now();
  FrameStats snapshot = {};
  {
    const std::unique_lock lock(frame_stats.mutex);
    snapshot = frame_stats.values;
    frame_stats.values = {};
    frame_stats.material_update_caches.clear();
  }

  bool plot_gpu = false;
  double gpu_busy_ms = 0.0;
  double gpu_span_ms = 0.0;
  {
    const std::unique_lock lock(gpu_state.mutex);
    gpu_state.present_count += 1u;
    auto& due = gpu_state.pending_frames[gpu_state.present_count % GPU_READBACK_DELAY];
    if (!due.empty()) {
      const uint64_t frequency = gpu_state.timestamp_frequency;
      if (frequency != 0u && gpu_state.readback_data != nullptr) {
        plot_gpu = true;
        uint64_t total_ticks = 0u;
        uint64_t min_begin = UINT64_MAX;
        uint64_t max_end = 0u;
        for (const auto slot : due) {
          if (gpu_state.slot_states[slot] != GpuSlotState::PENDING) continue;
          gpu_state.slot_states[slot] = GpuSlotState::FREE;
          const uint64_t begin = gpu_state.readback_data[static_cast<size_t>(slot) * 2u];
          const uint64_t end = gpu_state.readback_data[static_cast<size_t>(slot) * 2u + 1u];
          if (end < begin) continue;
          total_ticks += end - begin;
          min_begin = std::min(min_begin, begin);
          max_end = std::max(max_end, end);
        }
        const double ticks_per_ms = static_cast<double>(frequency) / 1000.0;
        gpu_busy_ms = static_cast<double>(total_ticks) / ticks_per_ms;
        gpu_span_ms = (max_end >= min_begin)
                          ? static_cast<double>(max_end - min_begin) / ticks_per_ms
                          : 0.0;
      } else {
        for (const auto slot : due) {
          if (gpu_state.slot_states[slot] == GpuSlotState::PENDING) {
            gpu_state.slot_states[slot] = GpuSlotState::FREE;
          }
        }
      }
      due.clear();
    }
    due.swap(gpu_state.current_frame_slots);
  }

  bool hitch = false;
  double frame_ms = 0.0;
  double average_ms = 0.0;
  if (has_last_present) {
    frame_ms = std::chrono::duration<double, std::milli>(now - last_present_time).count();
    average_ms = average_frame_ms;
    if (average_frame_ms > 0.0 && frame_ms > 25.0 && frame_ms > 2.0 * average_frame_ms) {
      hitch = true;
    }
    if (!hitch) {
      if (average_frame_ms > 0.0) {
        average_frame_ms += (frame_ms - average_frame_ms) * FRAME_AVERAGE_WEIGHT;
      } else {
        average_frame_ms = frame_ms;
      }
    }
  }
  last_present_time = now;
  has_last_present = true;

  TracyPlot("Pipelines created", static_cast<int64_t>(snapshot.pipelines));
  TracyPlot("Pipeline creation ms", snapshot.pipeline_ms);
  TracyPlot("Resources created", static_cast<int64_t>(snapshot.resources));
  TracyPlot("Resource MB created", static_cast<double>(snapshot.resource_bytes) / (1024.0 * 1024.0));
  TracyPlot("Command lists executed", static_cast<int64_t>(snapshot.command_lists));
  TracyPlot("Bones copied", static_cast<int64_t>(snapshot.bones_copied));
  TracyPlot("Bone copies", static_cast<int64_t>(snapshot.bone_copies));
  TracyPlot("Render target waits skipped", static_cast<int64_t>(snapshot.render_target_waits_skipped));
  TracyPlot("Render target tidy waits skipped", static_cast<int64_t>(snapshot.render_target_tidy_waits_skipped));
  TracyPlot("Render thread stops", static_cast<int64_t>(snapshot.render_thread_stops));
  TracyPlot("Render thread stops skipped", static_cast<int64_t>(snapshot.render_thread_stops_skipped));
  TracyPlot("Render thread stop ms", snapshot.render_thread_stop_ms);
  TracyPlot("Previous stop wait ms", snapshot.previous_stop_wait_ms);
  TracyPlot("Resource cleanup ms", snapshot.resource_cleanup_ms);
  TracyPlot("Material updates", static_cast<int64_t>(snapshot.material_updates));
  TracyPlot("Material updates reused", static_cast<int64_t>(snapshot.material_updates_reused));
  TracyPlot("Material updates redone", static_cast<int64_t>(snapshot.material_updates_redone));
  TracyPlot("Material updates check failed", static_cast<int64_t>(snapshot.material_updates_check_failed));
  TracyPlot("Material update ms", snapshot.material_update_ms);
  TracyPlot("Material update check ms", snapshot.material_update_check_ms);
  TracyPlot("Materials updated first time", static_cast<int64_t>(snapshot.material_updates_first_time));
  TracyPlot("Material updates repeated", static_cast<int64_t>(snapshot.material_updates_repeated));
  TracyPlot("Material update repeated ms", snapshot.material_update_repeated_ms);
  TracyPlot("Material updates unchanged", static_cast<int64_t>(snapshot.material_updates_unchanged));
  TracyPlot("Buffer view updates", static_cast<int64_t>(snapshot.buffer_view_updates));
  TracyPlot("Buffer view updates fast", static_cast<int64_t>(snapshot.buffer_view_updates_fast));
  TracyPlot("Buffer view updates check failed", static_cast<int64_t>(snapshot.buffer_view_updates_check_failed));
  TracyPlot("Buffer view update ms", snapshot.buffer_view_update_ms);
  TracyPlot("Upload pools created", static_cast<int64_t>(snapshot.upload_pools_created));
  TracyPlot("Lighting textures pooled", static_cast<int64_t>(snapshot.lighting_textures_pooled));
  TracyPlot("Lighting textures not pooled", static_cast<int64_t>(snapshot.lighting_textures_not_pooled));
  TracyPlot("Object updates", static_cast<int64_t>(snapshot.object_updates));
  TracyPlot("Object updates identical", static_cast<int64_t>(snapshot.object_updates_identical));
  TracyPlot("Object updates same place", static_cast<int64_t>(snapshot.object_updates_same_place));
  TracyPlot("Object updates skipped", static_cast<int64_t>(snapshot.object_updates_skipped));
  TracyPlot("Object updates identical kept", static_cast<int64_t>(snapshot.object_updates_identical_kept));
  TracyPlot("Bounds inside 5%", static_cast<int64_t>(snapshot.bounds_inside_5));
  TracyPlot("Bounds inside 10%", static_cast<int64_t>(snapshot.bounds_inside_10));
  TracyPlot("Bounds inside 20%", static_cast<int64_t>(snapshot.bounds_inside_20));
  TracyPlot("Feedback buffers created", static_cast<int64_t>(snapshot.feedback_buffers_created));
  TracyPlot("Feedback buffers reused", static_cast<int64_t>(snapshot.feedback_buffers_reused));
  TracyPlot("Hair shadow views", static_cast<int64_t>(snapshot.hair_shadow_views));
  TracyPlot("Hair shadow views empty", static_cast<int64_t>(snapshot.hair_shadow_views_empty));
  TracyPlot("Hair shadow views hidden", static_cast<int64_t>(snapshot.hair_shadow_views_hidden));
  TracyPlot("Hair shadow meshes", static_cast<int64_t>(snapshot.hair_shadow_meshes));
  TracyPlot("Unchanged work count ms", snapshot.unchanged_work_count_ms);
  TracyPlot("Object update hook ms", snapshot.object_update_hook_ms);
  if (plot_gpu) {
    TracyPlot("GPU busy ms", gpu_busy_ms);
    TracyPlot("GPU span ms", gpu_span_ms);
  }
  if (hitch) {
    const auto message = std::format(
        "Hitch: frame {:.1f} ms (avg {:.1f}) pipelines {} ({:.2f} ms) resources {} ({:.2f} MB)",
        frame_ms, average_ms, snapshot.pipelines, snapshot.pipeline_ms, snapshot.resources,
        static_cast<double>(snapshot.resource_bytes) / (1024.0 * 1024.0));
    TracyMessage(message.data(), message.size());
  }
  FrameMark;
}

inline void OnFinishPresent(command_queue* /*queue*/, swapchain* /*chain*/) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  EndZone(ZoneKind::PRESENT);
}

inline void OnBarrier(command_list* list, uint32_t /*count*/, const resource* /*resources*/,
                      const resource_usage* /*old_states*/, const resource_usage* /*new_states*/) {
  OnCommandRecorded(list);
}

inline void OnBeginRenderPass(command_list* list, uint32_t /*count*/,
                              const render_pass_render_target_desc* /*targets*/,
                              const render_pass_depth_stencil_desc* /*depth_stencil*/) {
  OnCommandRecorded(list);
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (list == nullptr) return;
  const std::unique_lock lock(gpu_state.mutex);
  if (const auto it = gpu_state.lists.find(list); it != gpu_state.lists.end()) {
    it->second.in_render_pass = true;
  }
}

inline void OnEndRenderPass(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (list == nullptr) return;
  const std::unique_lock lock(gpu_state.mutex);
  if (const auto it = gpu_state.lists.find(list); it != gpu_state.lists.end()) {
    it->second.in_render_pass = false;
  }
}

inline void OnBindRenderTargets(command_list* list, uint32_t /*count*/,
                                const resource_view* /*rtvs*/, resource_view /*dsv*/) {
  OnCommandRecorded(list);
}

inline bool OnDraw(command_list* list, uint32_t /*vertex_count*/, uint32_t /*instance_count*/,
                   uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnDrawIndexed(command_list* list, uint32_t /*index_count*/, uint32_t /*instance_count*/,
                          uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnDispatch(command_list* list, uint32_t /*group_count_x*/, uint32_t /*group_count_y*/,
                       uint32_t /*group_count_z*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnDrawOrDispatchIndirect(command_list* list, indirect_command /*type*/,
                                     resource /*buffer*/, uint64_t /*offset*/,
                                     uint32_t /*draw_count*/, uint32_t /*stride*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnCopyResource(command_list* list, resource /*source*/, resource /*dest*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnCopyBufferRegion(command_list* list, resource /*source*/, uint64_t /*source_offset*/,
                               resource /*dest*/, uint64_t /*dest_offset*/, uint64_t /*size*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnCopyBufferToTexture(command_list* list, resource /*source*/, uint64_t /*source_offset*/,
                                  uint32_t /*row_length*/, uint32_t /*slice_height*/,
                                  resource /*dest*/, uint32_t /*dest_subresource*/,
                                  const subresource_box* /*dest_box*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnCopyTextureRegion(command_list* list, resource /*source*/,
                                uint32_t /*source_subresource*/,
                                const subresource_box* /*source_box*/, resource /*dest*/,
                                uint32_t /*dest_subresource*/, const subresource_box* /*dest_box*/,
                                filter_mode /*filter*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnCopyTextureToBuffer(command_list* list, resource /*source*/,
                                  uint32_t /*source_subresource*/,
                                  const subresource_box* /*source_box*/, resource /*dest*/,
                                  uint64_t /*dest_offset*/, uint32_t /*row_length*/,
                                  uint32_t /*slice_height*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnResolveTextureRegion(command_list* list, resource /*source*/,
                                   uint32_t /*source_subresource*/,
                                   const subresource_box* /*source_box*/, resource /*dest*/,
                                   uint32_t /*dest_subresource*/, uint32_t /*dest_x*/,
                                   uint32_t /*dest_y*/, uint32_t /*dest_z*/, format /*format*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnClearDepthStencilView(command_list* list, resource_view /*dsv*/,
                                    const float* /*depth*/, const uint8_t* /*stencil*/,
                                    uint32_t /*rect_count*/, const rect* /*rects*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnClearRenderTargetView(command_list* list, resource_view /*rtv*/,
                                    const float* /*color*/, uint32_t /*rect_count*/,
                                    const rect* /*rects*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnClearUnorderedAccessViewUint(command_list* list, resource_view /*uav*/,
                                           const uint32_t* /*values*/, uint32_t /*rect_count*/,
                                           const rect* /*rects*/) {
  OnCommandRecorded(list);
  return false;
}

inline bool OnClearUnorderedAccessViewFloat(command_list* list, resource_view /*uav*/,
                                            const float* /*values*/, uint32_t /*rect_count*/,
                                            const rect* /*rects*/) {
  OnCommandRecorded(list);
  return false;
}

}  // namespace fate_extra::profiling

#endif
