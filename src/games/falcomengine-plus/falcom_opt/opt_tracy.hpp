#pragma once

#include <cstdint>

#include <include/reshade.hpp>

#include "../../../utils/pipeline.hpp"

#ifdef FALCOM_TRACY_ENABLE

#ifndef TRACY_ENABLE
#define TRACY_ENABLE
#endif

#include <Windows.h>
#include <d3d11.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>

#include <tracy/Tracy.hpp>
#include <tracy/TracyD3D11.hpp>

#include "../../../utils/hash.hpp"

#pragma comment(lib, "E:/Falcom Engine Slop Fix/Tracy/bin/TracyClient.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "advapi32.lib")

namespace falcom_opt::tracy_prof {

struct PipelineHashes {
  uint32_t ps_crc32 = 0u;
  uint32_t cs_crc32 = 0u;
};

struct ActiveHashes {
  uint32_t ps_crc32 = 0u;
  uint32_t cs_crc32 = 0u;
};

struct ProfileState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, PipelineHashes> pipeline_hashes;
  std::unordered_map<uint64_t, ActiveHashes> active;
};

inline ProfileState g_state;

struct ContextState {
  mutable std::shared_mutex mutex;
  TracyD3D11Ctx ctx = nullptr;
};

inline ContextState g_context;
inline std::optional<tracy::ScopedZone> g_active_cpu_zone;
inline std::optional<tracy::D3D11ZoneScope> g_active_gpu_zone;
inline std::atomic<uint64_t> g_frame_draws{0u};
inline std::atomic<uint64_t> g_frame_dispatches{0u};
inline std::atomic<uint64_t> g_frame_updates{0u};
inline std::atomic<uint64_t> g_frame_map_discards{0u};
inline std::atomic<uint64_t> g_frame_map_reads{0u};
inline std::atomic<uint64_t> g_frame_clears{0u};
inline std::atomic<uint64_t> g_frame_copies{0u};

struct ActiveZoneKey {
  uint64_t cmd_list_native = 0u;
  uint32_t crc32 = 0u;
  bool is_compute = false;
  bool valid = false;
  uint16_t vp_w = 0u;
  uint16_t vp_h = 0u;
};

inline ActiveZoneKey g_active_zone_key;

inline void OnAttach() {
  char existing[32768] = {};
  const DWORD length =
      GetEnvironmentVariableA("_NT_SYMBOL_PATH", existing, static_cast<DWORD>(sizeof(existing)));
  constexpr const char* kRequiredPaths[] = {
      "E:\\Falcom Engine Slop Fix\\Tracy\\bin",
      "E:\\RenoDX\\renodx\\build\\Release",
      "E:\\Falcom Engine Slop Fix\\Tracy\\pdbs\\kai",
      "E:\\Falcom Engine Slop Fix\\Tracy\\pdbs\\sora_2nd",
      "E:\\Falcom Engine Slop Fix\\Tracy\\pdbs\\sora_1st",
  };
  std::string updated = (length > 0u ? std::string(existing, length) : std::string());
  bool changed = false;
  for (const char* required : kRequiredPaths) {
    bool present = false;
    size_t start = 0u;
    while (start <= updated.size()) {
      const size_t separator = updated.find(';', start);
      const size_t token_end = (separator == std::string::npos ? updated.size() : separator);
      if (token_end > start
          && _stricmp(updated.substr(start, token_end - start).c_str(), required) == 0) {
        present = true;
        break;
      }
      if (separator == std::string::npos) break;
      start = separator + 1u;
    }
    if (present) continue;
    if (!updated.empty() && updated.back() != ';') {
      updated.push_back(';');
    }
    updated += required;
    changed = true;
  }
  if (changed) {
    SetEnvironmentVariableA("_NT_SYMBOL_PATH", updated.c_str());
  }
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  PipelineHashes hashes{};
  bool found = false;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    if (subobject.count == 0u || subobject.data == nullptr) continue;
    const bool is_pixel = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader;
    const bool is_compute = subobject.type == reshade::api::pipeline_subobject_type::compute_shader;
    if (!is_pixel && !is_compute) continue;
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const uint32_t crc32 =
        renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(desc->code), desc->code_size);
    if (is_pixel) {
      hashes.ps_crc32 = crc32;
    } else {
      hashes.cs_crc32 = crc32;
    }
    found = true;
  }
  if (!found) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.pipeline_hashes.insert_or_assign(info->pipeline.handle, hashes);
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.pipeline_hashes.erase(pipeline.handle);
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (!TracyIsConnected) return;
  if (cmd_list == nullptr) return;
  const bool bind_ps = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) != 0u;
  const bool bind_cs = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::compute_shader) != 0u;
  if (!bind_ps && !bind_cs) return;
  const uint64_t native_key = cmd_list->get_native();
  PipelineHashes hashes{};
  if (pipeline.handle != 0u) {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.pipeline_hashes.find(pipeline.handle); it != g_state.pipeline_hashes.end()) {
      hashes = it->second;
    }
  }
  const std::unique_lock lock(g_state.mutex);
  auto& active = g_state.active[native_key];
  if (bind_ps) {
    active.ps_crc32 = hashes.ps_crc32;
  }
  if (bind_cs) {
    active.cs_crc32 = hashes.cs_crc32;
  }
}

inline void ObservePass(reshade::api::command_list* cmd_list, bool is_compute) {
  if (cmd_list == nullptr) return;
  if (!TracyIsConnected) {
    if (g_active_cpu_zone.has_value()) {
      g_active_cpu_zone.reset();
    }
    if (g_active_gpu_zone.has_value()) {
      g_active_gpu_zone.reset();
    }
    g_active_zone_key = {};
    return;
  }
  const uint64_t native_key = cmd_list->get_native();
  uint32_t crc32 = 0u;
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.active.find(native_key); it != g_state.active.end()) {
      crc32 = is_compute ? it->second.cs_crc32 : it->second.ps_crc32;
    }
  }
  uint32_t rtv_count = 0u;
  bool dsv_bound = false;
  bool valid_om = false;
  bool valid_vp = false;
  uint16_t vp_w = 0u;
  uint16_t vp_h = 0u;
  auto* native_ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_key));
  if (native_ctx != nullptr) {
    std::array<ID3D11RenderTargetView*, 8> rtvs = {};
    ID3D11DepthStencilView* dsv = nullptr;
    native_ctx->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
    for (ID3D11RenderTargetView* rtv : rtvs) {
      if (rtv == nullptr) continue;
      ++rtv_count;
      rtv->Release();
    }
    dsv_bound = dsv != nullptr;
    if (dsv != nullptr) {
      dsv->Release();
    }
    valid_om = true;
    D3D11_VIEWPORT viewport = {};
    UINT viewport_count = 1u;
    native_ctx->RSGetViewports(&viewport_count, &viewport);
    if (viewport_count > 0u) {
      vp_w = static_cast<uint16_t>(viewport.Width);
      vp_h = static_cast<uint16_t>(viewport.Height);
      valid_vp = true;
    }
  }
  bool is_gbuffer = false;
  bool is_shadow_group = false;
  uint32_t group_crc32 = crc32;
  if (!is_compute && valid_om && rtv_count >= 3u && dsv_bound) {
    is_gbuffer = true;
    group_crc32 = 0xFFFFFFFEu;
  } else if (!is_compute && valid_vp && vp_w == 4096u && vp_h == 4096u
             && crc32 != 0x7EE16CCBu && crc32 != 0xDB25D13Eu && crc32 != 0x30190562u) {
    is_shadow_group = true;
    group_crc32 = 0xFFFFFFFDu;
  }
  if (g_active_zone_key.valid && g_active_zone_key.cmd_list_native == native_key
      && g_active_zone_key.is_compute == is_compute && g_active_zone_key.crc32 == group_crc32
      && g_active_zone_key.vp_w == vp_w && g_active_zone_key.vp_h == vp_h) {
    return;
  }
  TracyD3D11Ctx ctx = nullptr;
  {
    const std::shared_lock lock(g_context.mutex);
    ctx = g_context.ctx;
  }
  if (ctx == nullptr) {
    auto* device = cmd_list->get_device();
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
    auto* native_device = reinterpret_cast<ID3D11Device*>(
        static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
    auto* native_context = reinterpret_cast<ID3D11DeviceContext*>(
        static_cast<uintptr_t>(native_key));  // NOLINT(performance-no-int-to-ptr)
    if (native_device == nullptr || native_context == nullptr) return;
    TracyD3D11Ctx created = TracyD3D11Context(native_device, native_context);
    if (created == nullptr) return;
    TracyD3D11Ctx duplicate = nullptr;
    {
      const std::unique_lock lock(g_context.mutex);
      if (g_context.ctx == nullptr) {
        g_context.ctx = created;
        ctx = created;
      } else {
        ctx = g_context.ctx;
        duplicate = created;
      }
    }
    if (duplicate != nullptr) {
      TracyD3D11Destroy(duplicate);
    }
    if (ctx == nullptr) return;
  }
  std::string label;
  if (is_gbuffer) {
    label = std::format("PS GBUFFER [{}x{} {}RTV]", vp_w, vp_h, rtv_count);
  } else if (is_shadow_group) {
    label = "PS SHADOW_GRP [4096x4096]";
  } else if (is_compute) {
    label = std::format("CS 0x{:08X}", crc32);
  } else if (valid_vp && vp_w > 0u) {
    label = std::format("PS 0x{:08X} [{}x{}]", crc32, vp_w, vp_h);
  } else {
    label = std::format("PS 0x{:08X}", crc32);
  }
  if (g_active_cpu_zone.has_value()) {
    g_active_cpu_zone.reset();
  }
  if (g_active_gpu_zone.has_value()) {
    g_active_gpu_zone.reset();
  }
  g_active_cpu_zone.emplace(static_cast<uint32_t>(TracyLine), TracyFile, std::strlen(TracyFile),
                            TracyFunction, std::strlen(TracyFunction), nullptr, 0u, 12, true);
  g_active_cpu_zone->Name(label.c_str(), label.size());
  g_active_gpu_zone.emplace(ctx, static_cast<uint32_t>(TracyLine), TracyFile, std::strlen(TracyFile),
                            TracyFunction, std::strlen(TracyFunction), label.c_str(), label.size(), true);
  g_active_zone_key = {.cmd_list_native = native_key,
                       .crc32 = group_crc32,
                       .is_compute = is_compute,
                       .valid = true,
                       .vp_w = vp_w,
                       .vp_h = vp_h};
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t /*vertex_count*/,
                   uint32_t /*instance_count*/, uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  ObservePass(cmd_list, false);
  if (TracyIsConnected) {
    g_frame_draws.fetch_add(1u, std::memory_order_relaxed);
  }
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t /*index_count*/,
                          uint32_t /*instance_count*/, uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  ObservePass(cmd_list, false);
  if (TracyIsConnected) {
    g_frame_draws.fetch_add(1u, std::memory_order_relaxed);
  }
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource /*buffer*/, uint64_t /*offset*/,
                                     uint32_t /*draw_count*/, uint32_t /*stride*/) {
  const bool is_compute = type != reshade::api::indirect_command::draw
      && type != reshade::api::indirect_command::draw_indexed;
  ObservePass(cmd_list, is_compute);
  if (TracyIsConnected) {
    if (is_compute) {
      g_frame_dispatches.fetch_add(1u, std::memory_order_relaxed);
    } else {
      g_frame_draws.fetch_add(1u, std::memory_order_relaxed);
    }
  }
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t /*group_count_x*/,
                       uint32_t /*group_count_y*/, uint32_t /*group_count_z*/) {
  ObservePass(cmd_list, true);
  if (TracyIsConnected) {
    g_frame_dispatches.fetch_add(1u, std::memory_order_relaxed);
  }
  return false;
}

inline bool OnClearRenderTargetView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view /*rtv*/,
                                    const float* /*color*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  if (TracyIsConnected) {
    g_frame_clears.fetch_add(1u, std::memory_order_relaxed);
  }
  return false;
}

inline bool OnClearDepthStencilView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view /*dsv*/,
                                    const float* /*depth*/, const uint8_t* /*stencil*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  if (TracyIsConnected) {
    g_frame_clears.fetch_add(1u, std::memory_order_relaxed);
  }
  return false;
}

inline bool OnCopyResource(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                           reshade::api::resource /*dest*/) {
  if (TracyIsConnected) {
    g_frame_copies.fetch_add(1u, std::memory_order_relaxed);
  }
  return false;
}

inline bool OnCopyTextureRegion(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                                uint32_t /*source_subresource*/, const reshade::api::subresource_box* /*source_box*/,
                                reshade::api::resource /*dest*/, uint32_t /*dest_subresource*/,
                                const reshade::api::subresource_box* /*dest_box*/,
                                reshade::api::filter_mode /*filter*/) {
  if (TracyIsConnected) {
    g_frame_copies.fetch_add(1u, std::memory_order_relaxed);
  }
  return false;
}

inline bool OnUpdateBufferRegion(reshade::api::device* /*device*/, const void* /*data*/,
                                 reshade::api::resource /*dest*/, uint64_t /*dest_offset*/, uint64_t /*size*/) {
  if (TracyIsConnected) {
    g_frame_updates.fetch_add(1u, std::memory_order_relaxed);
  }
  return false;
}

inline void OnMapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource,
                              uint64_t /*offset*/, uint64_t size, reshade::api::map_access access,
                              void** /*data*/) {
  if (!TracyIsConnected) {
    if (g_active_cpu_zone.has_value()) {
      g_active_cpu_zone.reset();
    }
    if (g_active_gpu_zone.has_value()) {
      g_active_gpu_zone.reset();
    }
    g_active_zone_key = {};
    return;
  }
  if (access == reshade::api::map_access::write_discard) {
    g_frame_map_discards.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  if (access != reshade::api::map_access::read_only && access != reshade::api::map_access::read_write) return;
  g_frame_map_reads.fetch_add(1u, std::memory_order_relaxed);
  const std::string message = std::format("Map(READ) res=0x{:X} size={}", resource.handle, size);
  ZoneScopedNS("Map(READ)", 16);
  TracyMessage(message.c_str(), message.size());
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  if (!TracyIsConnected) {
    if (g_active_cpu_zone.has_value()) {
      g_active_cpu_zone.reset();
    }
    if (g_active_gpu_zone.has_value()) {
      g_active_gpu_zone.reset();
    }
    g_active_zone_key = {};
    return;
  }
  if (g_active_cpu_zone.has_value()) {
    g_active_cpu_zone.reset();
  }
  if (g_active_gpu_zone.has_value()) {
    g_active_gpu_zone.reset();
  }
  g_active_zone_key = {};
  ZoneScopedN("Present");
  TracyPlot("Draws", static_cast<int64_t>(g_frame_draws.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Dispatches", static_cast<int64_t>(g_frame_dispatches.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("UpdateBuffer", static_cast<int64_t>(g_frame_updates.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Map(Discard)", static_cast<int64_t>(g_frame_map_discards.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Map(Read)", static_cast<int64_t>(g_frame_map_reads.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Clears", static_cast<int64_t>(g_frame_clears.exchange(0u, std::memory_order_relaxed)));
  TracyPlot("Copies", static_cast<int64_t>(g_frame_copies.exchange(0u, std::memory_order_relaxed)));
  TracyD3D11Ctx ctx = nullptr;
  {
    const std::shared_lock lock(g_context.mutex);
    ctx = g_context.ctx;
  }
  if (ctx != nullptr) {
    TracyD3D11Collect(ctx);
  }
  FrameMark;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  if (g_active_cpu_zone.has_value()) {
    g_active_cpu_zone.reset();
  }
  if (g_active_gpu_zone.has_value()) {
    g_active_gpu_zone.reset();
  }
  g_active_zone_key = {};
  TracyD3D11Ctx ctx = nullptr;
  {
    const std::unique_lock lock(g_context.mutex);
    ctx = g_context.ctx;
    g_context.ctx = nullptr;
  }
  if (ctx != nullptr) {
    TracyD3D11Destroy(ctx);
  }
  const std::unique_lock lock(g_state.mutex);
  g_state.pipeline_hashes.clear();
  g_state.active.clear();
}

}  // namespace falcom_opt::tracy_prof

#else

namespace falcom_opt::tracy_prof {

inline void OnAttach() {}
inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* /*info*/, uint32_t /*subobject_count*/,
                           const reshade::api::pipeline_subobject* /*subobjects*/) {}
inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline /*pipeline*/) {}
inline void OnBindPipeline(reshade::api::command_list* /*cmd_list*/, reshade::api::pipeline_stage /*stages*/,
                           reshade::api::pipeline /*pipeline*/) {}
inline bool OnDraw(reshade::api::command_list* /*cmd_list*/, uint32_t /*vertex_count*/,
                   uint32_t /*instance_count*/, uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  return false;
}
inline bool OnDrawIndexed(reshade::api::command_list* /*cmd_list*/, uint32_t /*index_count*/,
                          uint32_t /*instance_count*/, uint32_t /*first_index*/, int32_t /*vertex_offset*/,
                          uint32_t /*first_instance*/) {
  return false;
}
inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* /*cmd_list*/,
                                     reshade::api::indirect_command /*type*/, reshade::api::resource /*buffer*/,
                                     uint64_t /*offset*/, uint32_t /*draw_count*/, uint32_t /*stride*/) {
  return false;
}
inline bool OnDispatch(reshade::api::command_list* /*cmd_list*/, uint32_t /*group_count_x*/,
                       uint32_t /*group_count_y*/, uint32_t /*group_count_z*/) {
  return false;
}
inline bool OnClearRenderTargetView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view /*rtv*/,
                                    const float* /*color*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  return false;
}
inline bool OnClearDepthStencilView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view /*dsv*/,
                                    const float* /*depth*/, const uint8_t* /*stencil*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  return false;
}
inline bool OnCopyResource(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                           reshade::api::resource /*dest*/) {
  return false;
}
inline bool OnCopyTextureRegion(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                                uint32_t /*source_subresource*/, const reshade::api::subresource_box* /*source_box*/,
                                reshade::api::resource /*dest*/, uint32_t /*dest_subresource*/,
                                const reshade::api::subresource_box* /*dest_box*/,
                                reshade::api::filter_mode /*filter*/) {
  return false;
}
inline bool OnUpdateBufferRegion(reshade::api::device* /*device*/, const void* /*data*/,
                                 reshade::api::resource /*dest*/, uint64_t /*dest_offset*/, uint64_t /*size*/) {
  return false;
}
inline void OnMapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource /*resource*/,
                              uint64_t /*offset*/, uint64_t /*size*/, reshade::api::map_access /*access*/,
                              void** /*data*/) {}
inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {}
inline void OnDestroyDevice(reshade::api::device* /*device*/) {}

}  // namespace falcom_opt::tracy_prof

#endif
