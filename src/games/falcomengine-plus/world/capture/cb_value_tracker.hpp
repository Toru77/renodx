#pragma once

// CPU mirror of the first bytes of small constant buffers.
//
// The pool needs the draw-time instanceOffset_g (cb_instance, b1) on the CPU
// before the draw, so it can copy exactly the instance elements the draw
// reads. utils::constants is not reliable for this buffer: a whole-buffer
// UpdateSubresource reaches it as size == UINT64_MAX, which clears its cache,
// and deferred-context updates arrive as update_buffer_region_command, which
// it does not handle. This tracker mirrors every CPU write path (initial
// data, map/unmap, update on the device and on command lists) for buffers of
// at most kTrackedCbMaxBytes. The pool also copies b1 on the GPU at each
// draw and compares at resolve, so a wrong mirror shows up as a counter
// instead of wrong geometry.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../bvh/perf_gate.hpp"
#include "../rtxdi/rtxdi_input_validation.hpp"
#include "../rtxdi/rtxdi_state.hpp"
#include "../world_state.hpp"

namespace falcom_world {

inline constexpr uint64_t kTrackedCbMaxBytes = 1536u;
#if defined(FALCOM_NRD_ENABLED)
inline constexpr uint32_t kTrackedCbBytes = 1536u;  // RTXDI camera uses the exact 96-row scene CB range
#else
inline constexpr uint32_t kTrackedCbBytes = 768u;
#endif
inline constexpr uint32_t kCbEpochInit = UINT32_MAX;  // mirror holds only the creation data; valid until the first tracked write

struct TrackedCb {
  std::array<uint8_t, kTrackedCbBytes> bytes = {};
  uint64_t size = 0u;
  uint8_t* mapped = nullptr;
  uint64_t valid_bytes = 0u;  // contiguous prefix of the buffer the mirror holds
  uint64_t write_sequence = 0u;
  uint32_t epoch = 0u;
};

struct CbValueTracker {
  std::mutex mutex;
  std::atomic<uint32_t> mapped_count{0u};  // tracked buffers with a live mapped pointer
  std::array<std::atomic<uint64_t>, 1024> init_bloom{};
  std::unordered_map<uint64_t, TrackedCb> buffers;
  // command list -> resource -> bytes as that deferred recording wrote them
  std::unordered_map<uint64_t, std::unordered_map<uint64_t, TrackedCb>> deferred;
};

inline CbValueTracker& CbTracker() {
  static CbValueTracker tracker;
  return tracker;
}

#if defined(FALCOM_NRD_ENABLED)
inline bool SeedInitialSceneCpuMirror(uintptr_t device, uint64_t buffer, uint64_t offset, uint64_t size) {
  if (size < RTXDI_INPUT_SCENE_REQUIRED_ROWS * 16u || size > RTXDI_INPUT_SCENE_ROWS * 16u
      || (size % 16u) != 0u || offset > kTrackedCbBytes || size > kTrackedCbBytes - offset) return false;
  std::array<uint8_t, kTrackedCbBytes> initial = {};
  {
    auto& tracker = CbTracker();
    std::lock_guard lock(tracker.mutex);
    const auto found = tracker.buffers.find(buffer);
    if (found == tracker.buffers.end() || found->second.epoch != kCbEpochInit
        || found->second.size < offset + size || found->second.valid_bytes < offset + size) return false;
    std::copy_n(found->second.bytes.data() + offset, static_cast<size_t>(size), initial.data());
  }
  rtxdi::SeedSceneCpuMirrorInitial(device, buffer, offset, size, initial.data());
  return true;
}
#endif

inline bool CbMirrorCurrent(const TrackedCb& tracked, uint32_t epoch) { return tracked.epoch == epoch || tracked.epoch == kCbEpochInit; }

inline uint32_t CbInitBloomBit(uint64_t handle) { return static_cast<uint32_t>((handle * 0x9E3779B97F4A7C15ull) >> 48); }

inline void NoteUntrackedCbWrite(reshade::api::resource resource) {
  auto& tracker = CbTracker();
  const uint32_t bit = CbInitBloomBit(resource.handle);
  if ((tracker.init_bloom[bit >> 6].load(std::memory_order_relaxed) & (uint64_t{1} << (bit & 63u))) == 0u) return;
  std::lock_guard lock(tracker.mutex);
  const auto it = tracker.buffers.find(resource.handle);
  if (it == tracker.buffers.end() || it->second.epoch != kCbEpochInit) return;
  it->second.valid_bytes = 0u;
  it->second.epoch = 0u;
}

// Copies the part of [offset, offset + size) that overlaps the mirrored
// bytes. `data` points at the start of the written region.
inline void MirrorCbWrite(TrackedCb* tracked, const void* data, uint64_t offset, uint64_t size) {
  if (data == nullptr || offset >= kTrackedCbBytes) return;
  const uint32_t epoch = g_state.tracking_epoch.load(std::memory_order_relaxed);
  if (tracked->epoch != epoch) {
    if (tracked->epoch != kCbEpochInit) {
      tracked->valid_bytes = 0u;
    }
    tracked->epoch = epoch;
  }
  const uint64_t count = (std::min)(size, static_cast<uint64_t>(kTrackedCbBytes) - offset);
  std::memcpy(tracked->bytes.data() + offset, data, static_cast<size_t>(count));
  if (tracked->write_sequence != UINT64_MAX) ++tracked->write_sequence;
  if (offset <= tracked->valid_bytes && offset + count > tracked->valid_bytes) {
    tracked->valid_bytes = offset + count;
  }
}

inline void OnInitResourceCbTracker(
    reshade::api::device* device,
    const reshade::api::resource_desc& desc,
    const reshade::api::subresource_data* initial_data,
    reshade::api::resource_usage initial_state,
    reshade::api::resource resource) {
  (void)device;
  (void)initial_state;
  if (desc.type != reshade::api::resource_type::buffer) return;
  if ((desc.usage & reshade::api::resource_usage::constant_buffer) == 0u) return;
  if (desc.buffer.size == 0u || desc.buffer.size > kTrackedCbMaxBytes) return;
  TrackedCb tracked;
  tracked.size = desc.buffer.size;
  if (initial_data != nullptr) {
    MirrorCbWrite(&tracked, initial_data->data, 0u, desc.buffer.size);
    tracked.epoch = kCbEpochInit;
    const uint32_t bit = CbInitBloomBit(resource.handle);
    CbTracker().init_bloom[bit >> 6].fetch_or(uint64_t{1} << (bit & 63u), std::memory_order_relaxed);
  }
  auto& tracker = CbTracker();
  std::lock_guard lock(tracker.mutex);
  const auto [it, inserted] = tracker.buffers.try_emplace(resource.handle, tracked);
  if (!inserted) {
    if (it->second.mapped != nullptr) {
      tracker.mapped_count.fetch_sub(1u, std::memory_order_relaxed);
    }
    it->second = tracked;
  }
}

inline void OnDestroyResourceCbTracker(reshade::api::device* device, reshade::api::resource resource) {
#if defined(FALCOM_NRD_ENABLED)
  rtxdi::InvalidateSceneCpuMirror(reinterpret_cast<uintptr_t>(device), resource.handle);
#else
  (void)device;
#endif
  auto& tracker = CbTracker();
  std::lock_guard lock(tracker.mutex);
  const auto it = tracker.buffers.find(resource.handle);
  if (it == tracker.buffers.end()) return;
  if (it->second.mapped != nullptr) {
    tracker.mapped_count.fetch_sub(1u, std::memory_order_relaxed);
  }
  tracker.buffers.erase(it);
}

inline void OnMapBufferRegionCbTracker(
    reshade::api::device* device,
    reshade::api::resource resource,
    uint64_t offset,
    uint64_t size,
    reshade::api::map_access access,
    void** data) {
  const bvh::PoolCpuTimer cb_timer{&bvh::g_perf_gate.block_us[bvh::kPerfBlockCbHooks]};
#if defined(FALCOM_NRD_ENABLED)
  if (rtxdi::SceneRequested() && access != reshade::api::map_access::read_only && data != nullptr && *data != nullptr) {
    rtxdi::BeginSceneCpuMap(reinterpret_cast<uintptr_t>(device), resource.handle, offset, size, *data);
  }
#endif
  if (!CaptureActive()) {
    if (access != reshade::api::map_access::read_only) {
      NoteUntrackedCbWrite(resource);
    }
    return;
  }
  (void)device;
  (void)size;
  if (data == nullptr || *data == nullptr || access == reshade::api::map_access::read_only) return;
  auto& tracker = CbTracker();
  std::lock_guard lock(tracker.mutex);
  const auto it = tracker.buffers.find(resource.handle);
  if (it == tracker.buffers.end() || offset != 0u) return;
  if (it->second.mapped == nullptr) {
    tracker.mapped_count.fetch_add(1u, std::memory_order_relaxed);
  }
  it->second.mapped = static_cast<uint8_t*>(*data);
}

inline void OnUnmapBufferRegionCbTracker(reshade::api::device* device, reshade::api::resource resource) {
  const bvh::PoolCpuTimer cb_timer{&bvh::g_perf_gate.block_us[bvh::kPerfBlockCbHooks]};
#if defined(FALCOM_NRD_ENABLED)
  if (rtxdi::SceneRequested()) {
    rtxdi::FinishSceneCpuMap(reinterpret_cast<uintptr_t>(device), resource.handle, g_state.frame.load(std::memory_order_relaxed));
  }
#endif
  (void)device;
  auto& tracker = CbTracker();
  if (tracker.mapped_count.load(std::memory_order_relaxed) == 0u && !CaptureActive()) return;
  std::lock_guard lock(tracker.mutex);
  const auto it = tracker.buffers.find(resource.handle);
  if (it == tracker.buffers.end() || it->second.mapped == nullptr) return;
  if (CaptureActive()) {
    MirrorCbWrite(&it->second, it->second.mapped, 0u, it->second.size);
  } else {
    it->second.valid_bytes = 0u;
    it->second.epoch = 0u;
  }
  it->second.mapped = nullptr;
  tracker.mapped_count.fetch_sub(1u, std::memory_order_relaxed);
}

inline void TrackCbUpdate(
    reshade::api::command_list* cmd_list,
    reshade::api::resource resource,
    const void* data,
    uint64_t offset,
    uint64_t size) {
  const bvh::PoolCpuTimer cb_timer{&bvh::g_perf_gate.block_us[bvh::kPerfBlockCbHooks]};
  if (!CaptureActive()) {
    NoteUntrackedCbWrite(resource);
    return;
  }
  auto& tracker = CbTracker();
  std::lock_guard lock(tracker.mutex);
  const auto it = tracker.buffers.find(resource.handle);
  if (it == tracker.buffers.end()) return;
  // UINT64_MAX means "the whole buffer" (UpdateSubresource without a box).
  if (size == UINT64_MAX) {
    size = it->second.size;
  }
  if (cmd_list != nullptr) {
    auto& recorded = tracker.deferred[reinterpret_cast<uintptr_t>(cmd_list)];
    auto [entry, inserted] = recorded.try_emplace(resource.handle, it->second);
    (void)inserted;
    entry->second.mapped = nullptr;
    MirrorCbWrite(&entry->second, data, offset, size);
  }
  MirrorCbWrite(&it->second, data, offset, size);
}

inline bool OnUpdateBufferRegionCbTracker(
    reshade::api::device* device,
    const void* data,
    reshade::api::resource resource,
    uint64_t offset,
    uint64_t size) {
#if defined(FALCOM_NRD_ENABLED)
  if (rtxdi::SceneRequested()) {
    uint64_t write_size = size;
    if (size == UINT64_MAX && device != nullptr) {
      const auto desc = device->get_resource_desc(resource);
      if (desc.type == reshade::api::resource_type::buffer && offset <= desc.buffer.size) {
        write_size = desc.buffer.size - offset;
      }
    }
    if (write_size != UINT64_MAX) {
      rtxdi::MirrorSceneCpuWrite(reinterpret_cast<uintptr_t>(device), resource.handle, data, offset,
                                 write_size, g_state.frame.load(std::memory_order_relaxed));
    }
  }
#else
  (void)device;
#endif
  TrackCbUpdate(nullptr, resource, data, offset, size);
  return false;
}

inline bool OnUpdateBufferRegionCommandCbTracker(
    reshade::api::command_list* cmd_list,
    const void* data,
    reshade::api::resource resource,
    uint64_t offset,
    uint64_t size) {
  TrackCbUpdate(cmd_list, resource, data, offset, size);
  return false;
}

// A finished (or destroyed) deferred recording no longer sees its own writes.
inline void ForgetDeferredCbWrites(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr) return;
  auto& tracker = CbTracker();
  std::lock_guard lock(tracker.mutex);
  tracker.deferred.erase(reinterpret_cast<uintptr_t>(cmd_list));
}

inline void OnResetCommandListCbTracker(reshade::api::command_list* cmd_list) {
  ForgetDeferredCbWrites(cmd_list);
}

inline void OnDestroyCommandListCbTracker(reshade::api::command_list* cmd_list) {
  ForgetDeferredCbWrites(cmd_list);
}

// The first `bytes` of a tracked constant buffer as a draw recorded on
// `cmd_list` sees them.
inline bool ReadTrackedCbBytes(reshade::api::command_list* cmd_list, reshade::api::resource resource, void* out,
                               uint64_t bytes, uint64_t offset = 0u, uint64_t* write_sequence = nullptr) {
  if (out == nullptr || resource.handle == 0u || offset > kTrackedCbBytes || bytes > kTrackedCbBytes - offset) return false;
  const uint64_t end = offset + bytes;
  auto& tracker = CbTracker();
  std::lock_guard lock(tracker.mutex);
  const uint32_t epoch = g_state.tracking_epoch.load(std::memory_order_relaxed);
  if (cmd_list != nullptr && !tracker.deferred.empty()) {
    const auto list_it = tracker.deferred.find(reinterpret_cast<uintptr_t>(cmd_list));
    if (list_it != tracker.deferred.end()) {
      const auto entry_it = list_it->second.find(resource.handle);
      if (entry_it != list_it->second.end() && CbMirrorCurrent(entry_it->second, epoch)
          && entry_it->second.valid_bytes >= end) {
        std::memcpy(out, entry_it->second.bytes.data() + offset, static_cast<size_t>(bytes));
        if (write_sequence != nullptr) *write_sequence = entry_it->second.write_sequence;
        return true;
      }
    }
  }
  const auto it = tracker.buffers.find(resource.handle);
  if (it == tracker.buffers.end() || !CbMirrorCurrent(it->second, epoch) || it->second.valid_bytes < end) return false;
  std::memcpy(out, it->second.bytes.data() + offset, static_cast<size_t>(bytes));
  if (write_sequence != nullptr) *write_sequence = it->second.write_sequence;
  return true;
}

struct TrackedCbInfo {
  bool tracked = false;
  uint64_t size = 0u;
  uint64_t valid_bytes = 0u;
  uint64_t write_sequence = 0u;
};

// What the tracker holds for a buffer (no bytes): tracked, its size and the mirrored prefix.
inline void DescribeTrackedCb(reshade::api::resource resource, TrackedCbInfo* out) {
  *out = TrackedCbInfo{};
  auto& tracker = CbTracker();
  std::lock_guard lock(tracker.mutex);
  const auto it = tracker.buffers.find(resource.handle);
  if (it == tracker.buffers.end()) return;
  const uint32_t epoch = g_state.tracking_epoch.load(std::memory_order_relaxed);
  out->tracked = true;
  out->size = it->second.size;
  out->valid_bytes = CbMirrorCurrent(it->second, epoch) ? it->second.valid_bytes : 0u;
  out->write_sequence = it->second.write_sequence;
}

// First int of a tracked constant buffer (instanceOffset_g for b1).
inline bool ReadTrackedCbInt(reshade::api::command_list* cmd_list, reshade::api::resource resource, int32_t* out) {
  return ReadTrackedCbBytes(cmd_list, resource, out, sizeof(int32_t));
}

inline void RegisterCbTracker() {
  reshade::register_event<reshade::addon_event::init_resource>(OnInitResourceCbTracker);
  reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResourceCbTracker);
  reshade::register_event<reshade::addon_event::map_buffer_region>(OnMapBufferRegionCbTracker);
  reshade::register_event<reshade::addon_event::unmap_buffer_region>(OnUnmapBufferRegionCbTracker);
  reshade::register_event<reshade::addon_event::update_buffer_region>(OnUpdateBufferRegionCbTracker);
  reshade::register_event<reshade::addon_event::update_buffer_region_command>(OnUpdateBufferRegionCommandCbTracker);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandListCbTracker);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandListCbTracker);
}

inline void UnregisterCbTracker() {
  reshade::unregister_event<reshade::addon_event::init_resource>(OnInitResourceCbTracker);
  reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResourceCbTracker);
  reshade::unregister_event<reshade::addon_event::map_buffer_region>(OnMapBufferRegionCbTracker);
  reshade::unregister_event<reshade::addon_event::unmap_buffer_region>(OnUnmapBufferRegionCbTracker);
  reshade::unregister_event<reshade::addon_event::update_buffer_region>(OnUpdateBufferRegionCbTracker);
  reshade::unregister_event<reshade::addon_event::update_buffer_region_command>(OnUpdateBufferRegionCommandCbTracker);
  reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandListCbTracker);
  reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandListCbTracker);
}

}  // namespace falcom_world
