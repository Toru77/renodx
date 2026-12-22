#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>
#include <d3d12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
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
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/format.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/log.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/state.hpp"
#include "./frame_images.hpp"
#include "./material_copies.hpp"
#include "./material_updates.hpp"

namespace fate_extra::profiling {

using namespace reshade::api;

inline constexpr uint32_t GPU_SLOT_COUNT = 32768u;
inline constexpr uint32_t GPU_QUERY_COUNT = GPU_SLOT_COUNT * 2u;
inline constexpr uint32_t GPU_READBACK_DELAY = 8u;
inline constexpr size_t GPU_PASS_MESSAGE_LIMIT = 60000u;
inline constexpr double FRAME_AVERAGE_WEIGHT = 1.0 / 60.0;

struct FrameStats {
  uint64_t pipelines = 0u;
  double pipeline_ms = 0.0;
  uint64_t resources = 0u;
  uint64_t resource_bytes = 0u;
  uint64_t command_lists = 0u;
};

struct FrameStatsState {
  std::shared_mutex mutex;
  FrameStats values = {};
};
inline FrameStatsState frame_stats;

enum class PassKind : uint8_t {
  NONE = 0,
  GRAPHICS = 1,
  COMPUTE = 2,
  COPY = 3,
};

struct PassTargets {
  uint32_t rtv_count = 0u;
  std::array<resource_view, 8> rtvs = {};
  resource_view dsv = {};
};

struct CommandListState {
  uint64_t generation = 0u;
  bool in_render_pass = false;
  bool pending_render_pass_end = false;
  bool timing_disabled = false;
  PassTargets targets = {};
  PassKind active_kind = PassKind::NONE;
  int32_t active_slot = -1;
  uint32_t active_width = 0u;
  uint32_t active_height = 0u;
  format active_format = format::unknown;
  bool active_depth_only = false;
  uint32_t active_shader_hash = 0u;
  uint32_t active_draws = 0u;
  uint32_t active_dispatches = 0u;
  std::vector<uint32_t> slots;
};

enum class GpuSlotState : uint8_t {
  FREE,
  RECORDING,
  CLOSED,
  PENDING,
};

struct GpuPassMeta {
  PassKind kind = PassKind::NONE;
  bool depth_only = false;
  uint32_t width = 0u;
  uint32_t height = 0u;
  format target_format = format::unknown;
  uint32_t shader_hash = 0u;
  uint32_t draws = 0u;
  uint32_t dispatches = 0u;
};

struct GpuState {
  std::shared_mutex mutex;
  std::unordered_map<command_list*, CommandListState> lists;
  std::array<GpuSlotState, GPU_SLOT_COUNT> slot_states = {};
  std::array<GpuPassMeta, GPU_SLOT_COUNT> slot_meta = {};
  uint32_t free_slot_count = GPU_SLOT_COUNT;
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
inline std::atomic<uint64_t> gpu_generation = 1u;
inline std::atomic<uint64_t> frame_draws = 0u;
inline std::atomic<uint64_t> frame_dispatches = 0u;
inline std::atomic<uint64_t> frame_copies = 0u;
inline bool capture_info_sent = false;
inline std::unordered_map<std::string, std::string> setting_values;

struct RecordedListCache {
  command_list* list = nullptr;
  uint64_t epoch = 0u;
  CommandListState* record = nullptr;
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

inline void ResetGpuTracking() {
  gpu_generation.fetch_add(1u, std::memory_order_acq_rel);
  gpu_state.current_frame_slots.clear();
  for (auto& batch : gpu_state.pending_frames) {
    batch.clear();
  }
  gpu_state.slot_states.fill(GpuSlotState::FREE);
  gpu_state.free_slot_count = GPU_SLOT_COUNT;
  gpu_state.next_slot = 0u;
  gpu_state.present_count = 0u;
  list_epoch.fetch_add(1u, std::memory_order_release);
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
    ResetGpuTracking();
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
    ResetGpuTracking();
    gpu_state.lists.clear();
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
  if (frame_images::recording_commands) return false;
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
  if (frame_images::recording_commands) return false;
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
  if (frame_images::recording_commands) return;
  const double elapsed_ms = EndZone(ZoneKind::PIPELINE);
  const std::unique_lock lock(frame_stats.mutex);
  frame_stats.values.pipelines += 1u;
  frame_stats.values.pipeline_ms += elapsed_ms;
}

inline void OnInitResource(device* /*dev*/, const resource_desc& desc,
                           const subresource_data* /*initial_data*/, resource_usage /*initial_state*/,
                           resource /*res*/) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (frame_images::recording_commands) return;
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

inline void ReleaseListSlotsLocked(CommandListState& entry) {
  for (const uint32_t slot : entry.slots) {
    if (gpu_state.slot_states[slot] == GpuSlotState::RECORDING
        || gpu_state.slot_states[slot] == GpuSlotState::CLOSED) {
      gpu_state.slot_states[slot] = GpuSlotState::FREE;
      ++gpu_state.free_slot_count;
    }
  }
  entry.slots.clear();
}

inline CommandListState* AcquireCommandList(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return nullptr;
  if (frame_images::recording_commands) return nullptr;
  if (list == nullptr) return nullptr;
  const uint64_t epoch = list_epoch.load(std::memory_order_acquire);
  auto& cache = recorded_list_cache;
  if (cache.list == list && cache.epoch == epoch && cache.record != nullptr) {
    return cache.record;
  }
  if (list->get_device() != owner_device.load(std::memory_order_acquire)) return nullptr;
  auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  if (native == nullptr || native->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return nullptr;
  const std::shared_lock lock(gpu_state.mutex);
  const uint64_t generation = gpu_generation.load(std::memory_order_acquire);
  const auto it = gpu_state.lists.find(list);
  if (it == gpu_state.lists.end() || it->second.generation != generation) return nullptr;
  cache = {.list = list, .epoch = list_epoch.load(std::memory_order_relaxed), .record = &it->second};
  return &it->second;
}

inline void BeginPass(command_list* list, CommandListState& entry, PassKind kind, uint32_t width,
                      uint32_t height, format target_format, bool depth_only, uint32_t shader_hash) {
  if (entry.timing_disabled) return;
  ID3D12QueryHeap* query_heap = nullptr;
  int32_t slot = -1;
  {
    const std::unique_lock lock(gpu_state.mutex);
    if (entry.generation != gpu_generation.load(std::memory_order_acquire)) {
      entry.timing_disabled = true;
      return;
    }
    if (gpu_state.query_heap == nullptr || gpu_state.readback_buffer == nullptr
        || gpu_state.readback_data == nullptr || gpu_state.free_slot_count == 0u) {
      entry.timing_disabled = true;
      return;
    }
    for (uint32_t attempt = 0u; attempt < GPU_SLOT_COUNT; ++attempt) {
      const uint32_t candidate = gpu_state.next_slot;
      gpu_state.next_slot = (candidate + 1u) % GPU_SLOT_COUNT;
      if (gpu_state.slot_states[candidate] == GpuSlotState::FREE) {
        gpu_state.slot_states[candidate] = GpuSlotState::RECORDING;
        --gpu_state.free_slot_count;
        slot = static_cast<int32_t>(candidate);
        query_heap = gpu_state.query_heap;
        break;
      }
    }
    if (slot < 0) {
      entry.timing_disabled = true;
      return;
    }
  }
  entry.active_kind = kind;
  entry.active_slot = slot;
  entry.active_width = width;
  entry.active_height = height;
  entry.active_format = target_format;
  entry.active_depth_only = depth_only;
  entry.active_shader_hash = shader_hash;
  entry.active_draws = 0u;
  entry.active_dispatches = 0u;
  entry.slots.push_back(static_cast<uint32_t>(slot));
  auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  native->EndQuery(query_heap, D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(slot) * 2u);
}

inline void EndActivePass(command_list* list, CommandListState& entry) {
  if (entry.active_kind == PassKind::NONE) return;
  const GpuPassMeta meta = {
      .kind = entry.active_kind,
      .depth_only = entry.active_depth_only,
      .width = entry.active_width,
      .height = entry.active_height,
      .target_format = entry.active_format,
      .shader_hash = entry.active_shader_hash,
      .draws = entry.active_draws,
      .dispatches = entry.active_dispatches,
  };
  const int32_t slot = entry.active_slot;
  ID3D12QueryHeap* query_heap = nullptr;
  ID3D12Resource* readback_buffer = nullptr;
  bool should_resolve = false;
  {
    const std::unique_lock lock(gpu_state.mutex);
    if (entry.generation != gpu_generation.load(std::memory_order_acquire)) return;
    if (slot >= 0 && gpu_state.slot_states[slot] == GpuSlotState::RECORDING) {
      if (gpu_state.query_heap == nullptr || gpu_state.readback_buffer == nullptr) {
        gpu_state.slot_states[slot] = GpuSlotState::FREE;
        ++gpu_state.free_slot_count;
      } else {
        gpu_state.slot_meta[slot] = meta;
        gpu_state.slot_states[slot] = GpuSlotState::CLOSED;
        query_heap = gpu_state.query_heap;
        readback_buffer = gpu_state.readback_buffer;
        should_resolve = true;
      }
    }
  }
  entry.active_kind = PassKind::NONE;
  entry.active_slot = -1;
  entry.active_width = 0u;
  entry.active_height = 0u;
  entry.active_format = format::unknown;
  entry.active_depth_only = false;
  entry.active_shader_hash = 0u;
  entry.active_draws = 0u;
  entry.active_dispatches = 0u;
  if (!should_resolve) return;
  auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  native->EndQuery(query_heap, D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(slot) * 2u + 1u);
  native->ResolveQueryData(query_heap, D3D12_QUERY_TYPE_TIMESTAMP, static_cast<UINT>(slot) * 2u,
                           2u, readback_buffer, static_cast<UINT64>(slot) * 2u * sizeof(uint64_t));
}

inline void FinishPendingPass(command_list* list, CommandListState& entry) {
  if (!entry.pending_render_pass_end) return;
  entry.pending_render_pass_end = false;
  EndActivePass(list, entry);
}

inline void BeginGraphicsPass(command_list* list, CommandListState& entry, uint32_t shader_hash) {
  uint32_t width = 0u;
  uint32_t height = 0u;
  format target_format = format::unknown;
  bool depth_only = false;
  auto* dev = list->get_device();
  if (dev != nullptr) {
    resource_view view = {};
    if (entry.targets.rtv_count > 0u) {
      view = entry.targets.rtvs[0];
    } else if (entry.targets.dsv.handle != 0u) {
      view = entry.targets.dsv;
      depth_only = true;
    }
    if (view.handle != 0u) {
      const resource res = dev->get_resource_from_view(view);
      if (res.handle != 0u) {
        const auto desc = dev->get_resource_desc(res);
        width = desc.texture.width;
        height = desc.texture.height;
        target_format = desc.texture.format;
      }
    }
  }
  BeginPass(list, entry, PassKind::GRAPHICS, width, height, target_format, depth_only, shader_hash);
}

inline void TrackGraphicsCommand(command_list* list, CommandListState& entry, bool count_draw,
                                 uint32_t pixel_shader_hash) {
  if (entry.active_kind != PassKind::GRAPHICS) {
    EndActivePass(list, entry);
    BeginGraphicsPass(list, entry, pixel_shader_hash);
  } else if (count_draw && entry.active_draws == 0u) {
    entry.active_shader_hash = pixel_shader_hash;
  }
  if (entry.active_kind == PassKind::GRAPHICS && count_draw) {
    ++entry.active_draws;
  }
}

inline void TrackCopyCommand(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (frame_images::recording_commands) return;
  frame_copies.fetch_add(1u, std::memory_order_relaxed);
  auto* entry = AcquireCommandList(list);
  if (entry == nullptr || entry->timing_disabled) return;
  FinishPendingPass(list, *entry);
  if (entry->in_render_pass) return;
  if (entry->active_kind != PassKind::COPY) {
    EndActivePass(list, *entry);
    BeginPass(list, *entry, PassKind::COPY, 0u, 0u, format::unknown, false, 0u);
  }
}

inline void MarkListFresh(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (list == nullptr || list->get_device() != owner_device.load(std::memory_order_acquire)) return;
  auto* native = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
  if (native == nullptr || native->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
  const std::unique_lock lock(gpu_state.mutex);
  const uint64_t generation = gpu_generation.load(std::memory_order_acquire);
  auto& entry = gpu_state.lists[list];
  if (entry.generation == generation) {
    ReleaseListSlotsLocked(entry);
  } else {
    entry.slots.clear();
  }
  entry = CommandListState{};
  entry.generation = generation;
  list_epoch.fetch_add(1u, std::memory_order_release);
}

inline void OnInitCommandList(command_list* list) {
  MarkListFresh(list);
}

inline void OnResetCommandList(command_list* list) {
  MarkListFresh(list);
}

inline void OnDestroyCommandList(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire)) return;
  if (list == nullptr) return;
  const std::unique_lock lock(gpu_state.mutex);
  const auto it = gpu_state.lists.find(list);
  if (it != gpu_state.lists.end()) {
    if (it->second.generation == gpu_generation.load(std::memory_order_acquire)) {
      ReleaseListSlotsLocked(it->second);
    }
    gpu_state.lists.erase(it);
  }
  list_epoch.fetch_add(1u, std::memory_order_release);
}

inline void OnCloseCommandList(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (list == nullptr) return;
  auto* entry = AcquireCommandList(list);
  if (entry == nullptr) return;
  if (entry->in_render_pass) {
    const int32_t slot = entry->active_slot;
    entry->active_kind = PassKind::NONE;
    entry->active_slot = -1;
    entry->active_draws = 0u;
    entry->active_dispatches = 0u;
    entry->active_shader_hash = 0u;
    entry->in_render_pass = false;
    entry->pending_render_pass_end = false;
    if (slot >= 0) {
      {
        const std::unique_lock lock(gpu_state.mutex);
        if (entry->generation == gpu_generation.load(std::memory_order_acquire)
            && gpu_state.slot_states[slot] == GpuSlotState::RECORDING) {
          gpu_state.slot_states[slot] = GpuSlotState::FREE;
          ++gpu_state.free_slot_count;
        }
      }
      if (!entry->slots.empty() && entry->slots.back() == static_cast<uint32_t>(slot)) {
        entry->slots.pop_back();
      }
    }
    return;
  }
  if (entry->timing_disabled) {
    entry->pending_render_pass_end = false;
    return;
  }
  EndActivePass(list, *entry);
  entry->pending_render_pass_end = false;
}

inline void OnExecuteCommandList(command_queue* queue, command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (frame_images::recording_commands) return;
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
  if (entry.generation != gpu_generation.load(std::memory_order_acquire)) {
    entry.slots.clear();
    return;
  }
  if (frequency != 0u && gpu_state.timestamp_frequency == 0u) {
    gpu_state.timestamp_frequency = frequency;
  }
  const bool can_read =
      gpu_state.timestamp_frequency != 0u && gpu_state.readback_data != nullptr;
  for (const uint32_t slot : entry.slots) {
    const auto state = gpu_state.slot_states[slot];
    if (state == GpuSlotState::CLOSED) {
      if (can_read) {
        gpu_state.slot_states[slot] = GpuSlotState::PENDING;
        gpu_state.current_frame_slots.push_back(slot);
      } else {
        gpu_state.slot_states[slot] = GpuSlotState::FREE;
        ++gpu_state.free_slot_count;
      }
    } else if (state == GpuSlotState::RECORDING) {
      gpu_state.slot_states[slot] = GpuSlotState::FREE;
      ++gpu_state.free_slot_count;
    }
  }
  entry.slots.clear();
  entry.active_kind = PassKind::NONE;
  entry.active_slot = -1;
  entry.active_draws = 0u;
  entry.active_dispatches = 0u;
  entry.active_shader_hash = 0u;
  entry.pending_render_pass_end = false;
  entry.in_render_pass = false;
}

inline void OnCommandRecorded(command_list* list) {
  auto* entry = AcquireCommandList(list);
  if (entry == nullptr || entry->timing_disabled) return;
  FinishPendingPass(list, *entry);
}

inline void TrackDrawCommand(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (frame_images::recording_commands) return;
  frame_draws.fetch_add(1u, std::memory_order_relaxed);
  auto* entry = AcquireCommandList(list);
  if (entry == nullptr || entry->timing_disabled) return;
  FinishPendingPass(list, *entry);
  if (entry->in_render_pass) {
    if (entry->active_kind == PassKind::GRAPHICS) {
      if (entry->active_draws == 0u) {
        entry->active_shader_hash = renodx::utils::state::GetCurrentShaderHash(
            list, pipeline_stage::pixel_shader);
      }
      ++entry->active_draws;
    }
    return;
  }
  const bool need_hash = entry->active_kind != PassKind::GRAPHICS || entry->active_draws == 0u;
  const uint32_t shader_hash = need_hash
      ? renodx::utils::state::GetCurrentShaderHash(list, pipeline_stage::pixel_shader)
      : 0u;
  TrackGraphicsCommand(list, *entry, true, shader_hash);
}

inline void TrackDispatchCommand(command_list* list) {
  if (!profiler_started.load(std::memory_order_acquire) || !TracyIsConnected) return;
  if (frame_images::recording_commands) return;
  frame_dispatches.fetch_add(1u, std::memory_order_relaxed);
  auto* entry = AcquireCommandList(list);
  if (entry == nullptr || entry->timing_disabled) return;
  FinishPendingPass(list, *entry);
  if (entry->in_render_pass) return;
  const uint32_t shader_hash = renodx::utils::state::GetCurrentShaderHash(
      list, pipeline_stage::compute_shader);
  if (entry->active_kind == PassKind::COMPUTE && entry->active_shader_hash == shader_hash) {
    ++entry->active_dispatches;
    return;
  }
  EndActivePass(list, *entry);
  BeginPass(list, *entry, PassKind::COMPUTE, 0u, 0u, format::unknown, false, shader_hash);
  if (entry->active_kind == PassKind::COMPUTE) {
    ++entry->active_dispatches;
  }
}

inline void OnPresent(command_queue* queue, swapchain* chain, const rect* /*source_rect*/,
                      const rect* /*dest_rect*/, uint32_t /*dirty_rect_count*/,
                      const rect* /*dirty_rects*/) {
  if (!profiler_started.load(std::memory_order_acquire)) return;
  if (!TracyIsConnected) {
    CloseAllZones();
    has_last_present = false;
    average_frame_ms = 0.0;
    {
      const std::unique_lock lock(frame_stats.mutex);
      frame_stats.values = {};
    }
    fate_extra::material_updates::material_fills.exchange(0u, std::memory_order_relaxed);
    fate_extra::material_updates::material_fills_reused.exchange(0u, std::memory_order_relaxed);
    fate_extra::material_updates::material_values_evaluated.exchange(0u, std::memory_order_relaxed);
    fate_extra::material_updates::material_values_copied.exchange(0u, std::memory_order_relaxed);
    fate_extra::material_updates::material_values_parallel.exchange(0u, std::memory_order_relaxed);
    fate_extra::material_copies::material_copies.exchange(0u, std::memory_order_relaxed);
    fate_extra::material_copies::material_copies_fast.exchange(0u, std::memory_order_relaxed);
    frame_draws.exchange(0u, std::memory_order_relaxed);
    frame_dispatches.exchange(0u, std::memory_order_relaxed);
    frame_copies.exchange(0u, std::memory_order_relaxed);
    {
      const std::unique_lock lock(gpu_state.mutex);
      ResetGpuTracking();
    }
    capture_info_sent = false;
    setting_values.clear();
    frame_images::OnPresent(queue, chain);
    return;
  }
  CloseAllZones();
  BeginZone(ZoneKind::PRESENT);

  const auto format_setting_value = [](const renodx::utils::settings::Setting& setting) -> std::string {
    using renodx::utils::settings::SettingValueType;
    switch (setting.value_type) {
      case SettingValueType::BOOLEAN:
        return setting.GetValue() != 0.f ? "1" : "0";
      case SettingValueType::INTEGER:
        return std::format("{}", static_cast<int>(std::lround(setting.GetValue())));
      case SettingValueType::FLOAT:
        return std::format("{}", setting.GetValue());
      case SettingValueType::INPUT_TEXT:
        return setting.GetTextValue();
      default:
        return {};
    }
  };

  if (!capture_info_sent) {
    uint32_t output_width = 0u;
    uint32_t output_height = 0u;
    format output_format = format::unknown;
    color_space output_color_space = color_space::unknown;
    if (chain != nullptr) {
      output_color_space = chain->get_color_space();
      auto* dev = chain->get_device();
      const auto back_buffer = chain->get_current_back_buffer();
      if (dev != nullptr && back_buffer.handle != 0u) {
        const auto desc = dev->get_resource_desc(back_buffer);
        output_width = desc.texture.width;
        output_height = desc.texture.height;
        output_format = desc.texture.format;
      }
    }
    HMODULE addon_module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                           | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&OnPresent), &addon_module);
    const uint64_t game_base = reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr));
    const uint64_t addon_base = reinterpret_cast<uint64_t>(addon_module);
    const auto format_name = [](format value) {
      std::ostringstream stream;
      stream << value;
      return stream.str();
    };
    const auto color_space_name = [](color_space value) {
      std::ostringstream stream;
      stream << value;
      return stream.str();
    };
    const auto message = std::format(
        "Capture info: game base 0x{:x} addon base 0x{:x} build {} {} output {}x{} {} {}",
        game_base, addon_base, __DATE__, __TIME__, output_width, output_height,
        format_name(output_format), color_space_name(output_color_space));
    TracyMessage(message.data(), message.size());
    capture_info_sent = true;
    setting_values.clear();
    if (auto* settings_list = renodx::utils::settings::settings; settings_list != nullptr) {
      std::string settings_text = "Settings: ";
      bool first_setting = true;
      for (const auto* setting : *settings_list) {
        if (setting == nullptr || setting->key.empty()) continue;
        const std::string value = format_setting_value(*setting);
        setting_values[setting->key] = value;
        if (!first_setting) settings_text.push_back(';');
        first_setting = false;
        settings_text += setting->key;
        settings_text.push_back('=');
        settings_text += value;
      }
      TracyMessage(settings_text.data(), settings_text.size());
    }
  } else if (auto* settings_list = renodx::utils::settings::settings; settings_list != nullptr) {
    for (const auto* setting : *settings_list) {
      if (setting == nullptr || setting->key.empty()) continue;
      const std::string value = format_setting_value(*setting);
      auto found = setting_values.find(setting->key);
      if (found == setting_values.end()) {
        setting_values[setting->key] = value;
        const auto message = std::format("Settings changed: {}=->{}", setting->key, value);
        TracyMessage(message.data(), message.size());
      } else if (found->second != value) {
        const auto message = std::format("Settings changed: {}={}->{}", setting->key, found->second, value);
        found->second = value;
        TracyMessage(message.data(), message.size());
      }
    }
  }

  const auto now = std::chrono::steady_clock::now();
  FrameStats snapshot = {};
  {
    const std::unique_lock lock(frame_stats.mutex);
    snapshot = frame_stats.values;
    frame_stats.values = {};
  }

  bool plot_gpu = false;
  double gpu_busy_ms = 0.0;
  double gpu_span_ms = 0.0;
  struct ReadbackPass {
    uint64_t begin = 0u;
    uint64_t end = 0u;
    GpuPassMeta meta = {};
  };
  std::vector<ReadbackPass> readback_passes;
  uint64_t gpu_frequency = 0u;
  {
    const std::unique_lock lock(gpu_state.mutex);
    gpu_state.present_count += 1u;
    auto& due = gpu_state.pending_frames[gpu_state.present_count % GPU_READBACK_DELAY];
    if (!due.empty()) {
      const uint64_t frequency = gpu_state.timestamp_frequency;
      if (frequency != 0u && gpu_state.readback_data != nullptr) {
        plot_gpu = true;
        gpu_frequency = frequency;
        readback_passes.reserve(due.size());
        for (const auto slot : due) {
          if (gpu_state.slot_states[slot] != GpuSlotState::PENDING) continue;
          gpu_state.slot_states[slot] = GpuSlotState::FREE;
          ++gpu_state.free_slot_count;
          const uint64_t begin = gpu_state.readback_data[static_cast<size_t>(slot) * 2u];
          const uint64_t end = gpu_state.readback_data[static_cast<size_t>(slot) * 2u + 1u];
          if (end < begin) continue;
          readback_passes.push_back(ReadbackPass{
              .begin = begin,
              .end = end,
              .meta = gpu_state.slot_meta[slot],
          });
        }
      } else {
        for (const auto slot : due) {
          if (gpu_state.slot_states[slot] == GpuSlotState::PENDING) {
            gpu_state.slot_states[slot] = GpuSlotState::FREE;
            ++gpu_state.free_slot_count;
          }
        }
      }
      due.clear();
    }
    due.swap(gpu_state.current_frame_slots);
  }

  if (plot_gpu && !readback_passes.empty()) {
    std::sort(readback_passes.begin(), readback_passes.end(),
              [](const ReadbackPass& lhs, const ReadbackPass& rhs) {
                if (lhs.begin != rhs.begin) return lhs.begin < rhs.begin;
                return lhs.end < rhs.end;
              });
    const double ticks_per_ms = static_cast<double>(gpu_frequency) / 1000.0;
    const uint64_t first_begin = readback_passes.front().begin;
    uint64_t max_end = first_begin;
    for (const auto& pass : readback_passes) {
      max_end = std::max(max_end, pass.end);
    }
    gpu_span_ms = static_cast<double>(max_end - first_begin) / ticks_per_ms;
    struct DisplayPass {
      double start_ms = 0.0;
      std::string name;
      double ms = 0.0;
      uint64_t draws = 0u;
      uint64_t dispatches = 0u;
    };
    const auto pass_name = [](const GpuPassMeta& meta) -> std::string {
      switch (meta.kind) {
        case PassKind::COPY:
          return "copy";
        case PassKind::COMPUTE:
          return std::format("compute 0x{:08x}", meta.shader_hash);
        case PassKind::GRAPHICS: {
          if (meta.depth_only) {
            return std::format("depth {}x{}", meta.width, meta.height);
          }
          std::ostringstream stream;
          stream << meta.width << 'x' << meta.height << ' ' << meta.target_format;
          return stream.str() + std::format(" 0x{:08x}", meta.shader_hash);
        }
        default:
          return "unknown";
      }
    };
    std::vector<DisplayPass> merged;
    bool has_rest = false;
    double rest_start_ms = 0.0;
    double rest_ms = 0.0;
    uint64_t rest_draws = 0u;
    uint64_t rest_dispatches = 0u;
    for (const auto& pass : readback_passes) {
      const double start_ms = static_cast<double>(pass.begin - first_begin) / ticks_per_ms;
      const double ms = static_cast<double>(pass.end - pass.begin) / ticks_per_ms;
      gpu_busy_ms += ms;
      if (ms < 0.01) {
        if (!has_rest) {
          has_rest = true;
          rest_start_ms = start_ms;
        }
        rest_ms += ms;
        rest_draws += pass.meta.draws;
        rest_dispatches += pass.meta.dispatches;
        continue;
      }
      const std::string name = pass_name(pass.meta);
      if (!merged.empty() && merged.back().name == name) {
        merged.back().ms += ms;
        merged.back().draws += pass.meta.draws;
        merged.back().dispatches += pass.meta.dispatches;
      } else {
        merged.push_back(DisplayPass{
            .start_ms = start_ms,
            .name = name,
            .ms = ms,
            .draws = pass.meta.draws,
            .dispatches = pass.meta.dispatches,
        });
      }
    }
    if (has_rest) {
      merged.push_back(DisplayPass{
          .start_ms = rest_start_ms,
          .name = "rest",
          .ms = rest_ms,
          .draws = rest_draws,
          .dispatches = rest_dispatches,
      });
    }
    std::string message = std::format("GPU passes ({} frames ago): ", GPU_READBACK_DELAY);
    bool first_entry = true;
    for (const auto& entry : merged) {
      std::string part = std::format("{:.2f}|{}|{:.2f}|{}|{}", entry.start_ms, entry.name, entry.ms,
                                     entry.draws, entry.dispatches);
      const size_t extra = part.size() + (first_entry ? 0u : 1u);
      if (message.size() + extra > GPU_PASS_MESSAGE_LIMIT) break;
      if (!first_entry) message.push_back(';');
      first_entry = false;
      message += part;
    }
    TracyMessage(message.data(), message.size());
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
  TracyPlot("Draw calls", static_cast<int64_t>(frame_draws.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Dispatches", static_cast<int64_t>(frame_dispatches.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Copies", static_cast<int64_t>(frame_copies.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Material fills", static_cast<int64_t>(
      fate_extra::material_updates::material_fills.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Material fills reused", static_cast<int64_t>(
      fate_extra::material_updates::material_fills_reused.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Material values evaluated", static_cast<int64_t>(
      fate_extra::material_updates::material_values_evaluated.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Material values copied", static_cast<int64_t>(
      fate_extra::material_updates::material_values_copied.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Material values parallel", static_cast<int64_t>(
      fate_extra::material_updates::material_values_parallel.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Material reuse mismatches", static_cast<int64_t>(
      fate_extra::material_updates::material_reuse_mismatches.load(std::memory_order_relaxed)));
  TracyPlot("Material copies", static_cast<int64_t>(
      fate_extra::material_copies::material_copies.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Material copies fast", static_cast<int64_t>(
      fate_extra::material_copies::material_copies_fast.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Material copy mismatches", static_cast<int64_t>(
      fate_extra::material_copies::material_copy_mismatches.load(std::memory_order_relaxed)));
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
  frame_images::OnPresent(queue, chain);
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

inline void OnBeginRenderPass(command_list* list, uint32_t count,
                              const render_pass_render_target_desc* targets,
                              const render_pass_depth_stencil_desc* depth_stencil) {
  auto* entry = AcquireCommandList(list);
  if (entry == nullptr || entry->timing_disabled) return;
  PassTargets new_targets = {};
  new_targets.rtv_count = std::min<uint32_t>(count, static_cast<uint32_t>(new_targets.rtvs.size()));
  if (targets != nullptr) {
    for (uint32_t i = 0u; i < new_targets.rtv_count; ++i) {
      new_targets.rtvs[i] = targets[i].view;
    }
  }
  new_targets.dsv = depth_stencil != nullptr ? depth_stencil->view : resource_view{};
  entry->pending_render_pass_end = false;
  EndActivePass(list, *entry);
  entry->targets = new_targets;
  BeginGraphicsPass(list, *entry, 0u);
  if (!entry->timing_disabled) {
    entry->in_render_pass = true;
  }
}

inline void OnEndRenderPass(command_list* list) {
  auto* entry = AcquireCommandList(list);
  if (entry == nullptr || entry->timing_disabled) return;
  entry->in_render_pass = false;
  if (entry->active_kind != PassKind::NONE) {
    entry->pending_render_pass_end = true;
  }
}

inline void OnBindRenderTargets(command_list* list, uint32_t count,
                                const resource_view* rtvs, resource_view dsv) {
  auto* entry = AcquireCommandList(list);
  if (entry == nullptr || entry->timing_disabled) return;
  if (entry->in_render_pass) return;
  PassTargets new_targets = {};
  new_targets.rtv_count = std::min<uint32_t>(count, static_cast<uint32_t>(new_targets.rtvs.size()));
  if (rtvs != nullptr) {
    for (uint32_t i = 0u; i < new_targets.rtv_count; ++i) {
      new_targets.rtvs[i] = rtvs[i];
    }
  }
  new_targets.dsv = dsv;
  bool same = entry->targets.rtv_count == new_targets.rtv_count
              && entry->targets.dsv.handle == new_targets.dsv.handle;
  for (uint32_t i = 0u; i < new_targets.rtv_count && same; ++i) {
    same = entry->targets.rtvs[i].handle == new_targets.rtvs[i].handle;
  }
  if (same) return;
  entry->pending_render_pass_end = false;
  EndActivePass(list, *entry);
  entry->targets = new_targets;
}

inline bool OnDraw(command_list* list, uint32_t /*vertex_count*/, uint32_t /*instance_count*/,
                   uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  TrackDrawCommand(list);
  return false;
}

inline bool OnDrawIndexed(command_list* list, uint32_t /*index_count*/, uint32_t /*instance_count*/,
                          uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  TrackDrawCommand(list);
  return false;
}

inline bool OnDispatch(command_list* list, uint32_t /*group_count_x*/, uint32_t /*group_count_y*/,
                       uint32_t /*group_count_z*/) {
  TrackDispatchCommand(list);
  return false;
}

inline bool OnDrawOrDispatchIndirect(command_list* list, indirect_command type,
                                     resource /*buffer*/, uint64_t /*offset*/,
                                     uint32_t /*draw_count*/, uint32_t /*stride*/) {
  switch (type) {
    case indirect_command::draw:
    case indirect_command::draw_indexed:
      TrackDrawCommand(list);
      break;
    case indirect_command::dispatch:
    case indirect_command::dispatch_mesh:
    case indirect_command::dispatch_rays:
      TrackDispatchCommand(list);
      break;
    default:
      OnCommandRecorded(list);
      break;
  }
  return false;
}

inline bool OnCopyResource(command_list* list, resource /*source*/, resource /*dest*/) {
  TrackCopyCommand(list);
  return false;
}

inline bool OnCopyBufferRegion(command_list* list, resource /*source*/, uint64_t /*source_offset*/,
                               resource /*dest*/, uint64_t /*dest_offset*/, uint64_t /*size*/) {
  TrackCopyCommand(list);
  return false;
}

inline bool OnCopyBufferToTexture(command_list* list, resource /*source*/, uint64_t /*source_offset*/,
                                  uint32_t /*row_length*/, uint32_t /*slice_height*/,
                                  resource /*dest*/, uint32_t /*dest_subresource*/,
                                  const subresource_box* /*dest_box*/) {
  TrackCopyCommand(list);
  return false;
}

inline bool OnCopyTextureRegion(command_list* list, resource /*source*/,
                                uint32_t /*source_subresource*/,
                                const subresource_box* /*source_box*/, resource /*dest*/,
                                uint32_t /*dest_subresource*/, const subresource_box* /*dest_box*/,
                                filter_mode /*filter*/) {
  TrackCopyCommand(list);
  return false;
}

inline bool OnCopyTextureToBuffer(command_list* list, resource /*source*/,
                                  uint32_t /*source_subresource*/,
                                  const subresource_box* /*source_box*/, resource /*dest*/,
                                  uint64_t /*dest_offset*/, uint32_t /*row_length*/,
                                  uint32_t /*slice_height*/) {
  TrackCopyCommand(list);
  return false;
}

inline bool OnResolveTextureRegion(command_list* list, resource /*source*/,
                                   uint32_t /*source_subresource*/,
                                   const subresource_box* /*source_box*/, resource /*dest*/,
                                   uint32_t /*dest_subresource*/, uint32_t /*dest_x*/,
                                   uint32_t /*dest_y*/, uint32_t /*dest_z*/, format /*format*/) {
  TrackCopyCommand(list);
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
