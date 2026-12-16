#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>

#include <include/reshade.hpp>

#include "./opt_report.hpp"

namespace falcom_opt::state_cache {

struct TargetState {
  uint32_t rtv_count = 0u;
  std::array<uint64_t, 8> rtv_handles = {};
  uint64_t dsv_handle = 0u;
  uint16_t vp_w = 0u;
  uint16_t vp_h = 0u;
  bool valid_om = false;
  bool valid_vp = false;
};

struct ClearRecord {
  bool is_clean = false;
  float color[4] = {};
  float depth = 0.0f;
  uint8_t stencil = 0u;
};

struct StateCounters {
  uint64_t redundant_clears_skipped = 0u;
};

struct State {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, TargetState> targets;
  std::unordered_map<uint64_t, ClearRecord> clears;
  StateCounters frame;
  StateCounters last_frame;
  StateCounters total;
};

inline State g_state;
inline float g_clear_dedup_setting = 1.f;
inline std::atomic<bool> g_clear_dedup_enabled{true};
inline std::atomic<uint32_t> g_clean_view_count{0u};

inline void SyncEnabled() {
  g_clear_dedup_enabled.store(g_clear_dedup_setting >= 0.5f, std::memory_order_relaxed);
}

inline bool GetTargetState(uint64_t cmd_native, TargetState* out) {
  if (out == nullptr) return false;
  const std::shared_lock lock(g_state.mutex);
  const auto it = g_state.targets.find(cmd_native);
  if (it == g_state.targets.end()) return false;
  *out = it->second;
  return true;
}

inline void OnBindRenderTargetsAndDepthStencil(reshade::api::command_list* cmd_list, uint32_t count,
                                               const reshade::api::resource_view* rtvs,
                                               reshade::api::resource_view dsv) {
  if (cmd_list == nullptr) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_state.mutex);
  auto& state = g_state.targets[native_key];
  state.rtv_count = 0u;
  state.rtv_handles.fill(0u);
  if (rtvs != nullptr) {
    const uint32_t limit = count < static_cast<uint32_t>(state.rtv_handles.size())
                               ? count
                               : static_cast<uint32_t>(state.rtv_handles.size());
    for (uint32_t index = 0u; index < limit; ++index) {
      state.rtv_handles[index] = rtvs[index].handle;
      if (rtvs[index].handle != 0u) {
        state.rtv_count += 1u;
      }
    }
  }
  state.dsv_handle = dsv.handle;
  state.valid_om = true;
}

inline void OnBindViewports(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count,
                            const reshade::api::viewport* viewports) {
  if (cmd_list == nullptr || first != 0u) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_state.mutex);
  auto& state = g_state.targets[native_key];
  if (count == 0u || viewports == nullptr) {
    state.vp_w = 0u;
    state.vp_h = 0u;
    state.valid_vp = false;
    return;
  }
  state.vp_w = static_cast<uint16_t>(viewports[0].width);
  state.vp_h = static_cast<uint16_t>(viewports[0].height);
  state.valid_vp = true;
}

inline void InvalidateBoundTargets(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_state.mutex);
  const auto target_it = g_state.targets.find(native_key);
  if (target_it == g_state.targets.end()) return;
  const auto& targets = target_it->second;
  const auto mark_dirty = [&clears = g_state.clears](uint64_t handle) {
    if (handle == 0u) return;
    if (const auto it = clears.find(handle); it != clears.end()) {
      if (it->second.is_clean) {
        it->second.is_clean = false;
        const uint32_t count = g_clean_view_count.load(std::memory_order_relaxed);
        if (count > 0u) {
          g_clean_view_count.store(count - 1u, std::memory_order_relaxed);
        }
      }
    }
  };
  mark_dirty(targets.dsv_handle);
  for (const uint64_t handle : targets.rtv_handles) {
    mark_dirty(handle);
  }
}

inline bool OnClearRenderTargetView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view rtv,
                                    const float* color, uint32_t rect_count,
                                    const reshade::api::rect* /*rects*/) {
  if (rtv.handle == 0u) return false;
  const std::unique_lock lock(g_state.mutex);
  auto& record = g_state.clears[rtv.handle];
  const bool dedup_enabled = g_clear_dedup_enabled.load(std::memory_order_relaxed);
  const bool full_clear = rect_count == 0u && color != nullptr;
  if (dedup_enabled && full_clear && record.is_clean
      && std::memcmp(record.color, color, sizeof(record.color)) == 0) {
    g_state.frame.redundant_clears_skipped += 1u;
    return true;
  }
  if (full_clear) {
    if (!record.is_clean) {
      record.is_clean = true;
      g_clean_view_count.fetch_add(1u, std::memory_order_relaxed);
    }
    std::memcpy(record.color, color, sizeof(record.color));
  } else if (record.is_clean) {
    record.is_clean = false;
    const uint32_t count = g_clean_view_count.load(std::memory_order_relaxed);
    if (count > 0u) {
      g_clean_view_count.store(count - 1u, std::memory_order_relaxed);
    }
  }
  return false;
}

inline bool OnClearDepthStencilView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view dsv,
                                    const float* depth, const uint8_t* stencil, uint32_t rect_count,
                                    const reshade::api::rect* /*rects*/) {
  if (dsv.handle == 0u) return false;
  const std::unique_lock lock(g_state.mutex);
  auto& record = g_state.clears[dsv.handle];
  const bool dedup_enabled = g_clear_dedup_enabled.load(std::memory_order_relaxed);
  const bool full_clear = rect_count == 0u && depth != nullptr && stencil != nullptr;
  if (dedup_enabled && full_clear && record.is_clean
      && std::memcmp(&record.depth, depth, sizeof(record.depth)) == 0 && record.stencil == *stencil) {
    g_state.frame.redundant_clears_skipped += 1u;
    return true;
  }
  if (full_clear) {
    if (!record.is_clean) {
      record.is_clean = true;
      g_clean_view_count.fetch_add(1u, std::memory_order_relaxed);
    }
    std::memcpy(&record.depth, depth, sizeof(record.depth));
    record.stencil = *stencil;
  } else if (record.is_clean) {
    record.is_clean = false;
    const uint32_t count = g_clean_view_count.load(std::memory_order_relaxed);
    if (count > 0u) {
      g_clean_view_count.store(count - 1u, std::memory_order_relaxed);
    }
  }
  return false;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t /*vertex_count*/, uint32_t /*instance_count*/,
                   uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  if (!g_clear_dedup_enabled.load(std::memory_order_relaxed)
      || g_clean_view_count.load(std::memory_order_relaxed) == 0u) {
    return false;
  }
  InvalidateBoundTargets(cmd_list);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t /*index_count*/,
                          uint32_t /*instance_count*/, uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  if (!g_clear_dedup_enabled.load(std::memory_order_relaxed)
      || g_clean_view_count.load(std::memory_order_relaxed) == 0u) {
    return false;
  }
  InvalidateBoundTargets(cmd_list);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list,
                                     reshade::api::indirect_command /*type*/, reshade::api::resource /*buffer*/,
                                     uint64_t /*offset*/, uint32_t /*draw_count*/, uint32_t /*stride*/) {
  if (!g_clear_dedup_enabled.load(std::memory_order_relaxed)
      || g_clean_view_count.load(std::memory_order_relaxed) == 0u) {
    return false;
  }
  InvalidateBoundTargets(cmd_list);
  return false;
}

inline void InvalidateAllClears() {
  const std::unique_lock lock(g_state.mutex);
  for (auto& [view_handle, record] : g_state.clears) {
    (void)view_handle;
    record.is_clean = false;
  }
  g_clean_view_count.store(0u, std::memory_order_relaxed);
}

inline bool OnCopyResource(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                           reshade::api::resource /*dest*/) {
  if (!g_clear_dedup_enabled.load(std::memory_order_relaxed)
      || g_clean_view_count.load(std::memory_order_relaxed) == 0u) {
    return false;
  }
  InvalidateAllClears();
  return false;
}

inline bool OnCopyTextureRegion(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                                uint32_t /*source_subresource*/, const reshade::api::subresource_box* /*source_box*/,
                                reshade::api::resource /*dest*/, uint32_t /*dest_subresource*/,
                                const reshade::api::subresource_box* /*dest_box*/,
                                reshade::api::filter_mode /*filter*/) {
  if (!g_clear_dedup_enabled.load(std::memory_order_relaxed)
      || g_clean_view_count.load(std::memory_order_relaxed) == 0u) {
    return false;
  }
  InvalidateAllClears();
  return false;
}

inline bool OnDispatch(reshade::api::command_list* /*cmd_list*/, uint32_t /*group_count_x*/,
                       uint32_t /*group_count_y*/, uint32_t /*group_count_z*/) {
  if (!g_clear_dedup_enabled.load(std::memory_order_relaxed)
      || g_clean_view_count.load(std::memory_order_relaxed) == 0u) {
    return false;
  }
  InvalidateAllClears();
  return false;
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  StateCounters last;
  StateCounters total;
  uint64_t tracked_targets = 0u;
  {
    const std::unique_lock lock(g_state.mutex);
    for (auto& [view_handle, record] : g_state.clears) {
      (void)view_handle;
      record.is_clean = false;
    }
    g_clean_view_count.store(0u, std::memory_order_relaxed);
    g_state.last_frame = g_state.frame;
    g_state.total.redundant_clears_skipped += g_state.frame.redundant_clears_skipped;
    g_state.frame = StateCounters{};
    last = g_state.last_frame;
    total = g_state.total;
    tracked_targets = static_cast<uint64_t>(g_state.targets.size());
  }
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  const std::string section = std::format(
      "[state_cache]\n"
      "state_cache: clear_dedup={} | tracked_targets={} | last_frame: redundant_clears_skipped={} "
      "| total: redundant_clears_skipped={}",
      (g_clear_dedup_enabled.load(std::memory_order_relaxed) ? "on" : "off"), tracked_targets,
      last.redundant_clears_skipped, total.redundant_clears_skipped);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.state_cache_section = section;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.targets.clear();
  g_state.clears.clear();
  g_clean_view_count.store(0u, std::memory_order_relaxed);
  g_state.frame = StateCounters{};
  g_state.last_frame = StateCounters{};
  g_state.total = StateCounters{};
}

}  // namespace falcom_opt::state_cache
