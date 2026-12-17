#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <shared_mutex>
#include <string>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/pipeline.hpp"
#include "../world/contract/dxbc_reflect.hpp"
#include "./opt_report.hpp"

namespace falcom_opt::shadow_timeslice {

inline constexpr uint32_t MAX_CASCADES = 4u;
inline constexpr uint32_t CASCADE_MTX_FLOATS = 16u;
inline constexpr uint32_t CASCADE_MTX_BYTES = 64u;
inline constexpr uint32_t MAX_SCENE_CB_BYTES = 8192u;
inline constexpr uint32_t DSV_CACHE_CAPACITY = 64u;
inline constexpr uint32_t INITIAL_WARMUP_FRAMES = 4u;
inline constexpr uint32_t CAMERA_CUT_WARMUP_FRAMES = 2u;
inline constexpr float CAMERA_CUT_DELTA_THRESHOLD = 0.35f;

inline float g_mode_setting = 1.f;
inline std::atomic<uint32_t> g_mode{1u};
inline std::atomic<uint32_t> g_mode_generation{0u};

inline void SyncMode() {
  const uint32_t mode = static_cast<uint32_t>(std::clamp(g_mode_setting, 0.f, 2.f) + 0.5f);
  if (g_mode.exchange(mode, std::memory_order_relaxed) != mode) {
    g_mode_generation.fetch_add(1u, std::memory_order_release);
  }
}

inline bool IsActive() {
  return g_mode.load(std::memory_order_relaxed) != 0u;
}

struct SceneCbLayout {
  uint32_t mtx_byte_offset = 0u;
  uint32_t cascade_count = 0u;
  uint32_t cb_min_bytes = 0u;
  bool valid = false;
};

struct LayoutState {
  mutable std::shared_mutex mutex;
  SceneCbLayout layout;
};

inline LayoutState g_layout_state;
inline std::atomic<bool> g_layout_ready{false};
inline SceneCbLayout g_layout_snapshot{};
inline std::array<uint8_t, MAX_SCENE_CB_BYTES> g_cb_patch_scratch{};

struct DsvCacheEntry {
  ID3D11DepthStencilView* view = nullptr;
  int8_t slice = -1;
  bool is_full_array_csm = false;
  bool is_square_shadow_diag = false;
  bool view_is_array = false;
  uint8_t view_array_size = 0u;
  uint8_t first_slice = 0u;
  uint8_t tex_array_size = 0u;
  uint32_t width = 0u;
  DXGI_FORMAT dsv_format = DXGI_FORMAT_UNKNOWN;
  uint32_t dsv_flags = 0u;
  uint32_t mip_slice = 0u;
  std::array<ID3D11DepthStencilView*, MAX_CASCADES> per_slice_dsvs{};
  uint32_t frame_clears = 0u;
  uint32_t frame_draws = 0u;
  uint32_t last_frame_clears = 0u;
  uint32_t last_frame_draws = 0u;
};

inline std::array<DsvCacheEntry, DSV_CACHE_CAPACITY> g_dsv_cache{};
inline uint32_t g_dsv_cache_count = 0u;
inline std::shared_mutex g_destroyed_dsv_mutex;
inline std::vector<ID3D11DepthStencilView*> g_destroyed_dsv_queue;
inline std::atomic<bool> g_has_destroyed_dsv{false};
inline int32_t g_current_dsv_index = -1;
inline std::atomic<bool> g_current_dsv_skip{false};

using ClearDepthStencilViewFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT,
                                                         UINT8);

struct CascadeState {
  bool should_skip_this_frame = false;
  bool skipped_this_frame = false;
  bool rendered_this_frame = false;
  bool has_latched_mtx = false;
  std::array<float, CASCADE_MTX_FLOATS> latched_mtx{};
};

// Render-thread schedule state; hot hooks only read/write it on the immediate/render thread.
inline std::array<CascadeState, MAX_CASCADES> g_cascades{};
inline uint32_t g_frame_index = 0u;
inline uint32_t g_warmup_frames = INITIAL_WARMUP_FRAMES;
inline uint32_t g_seen_mode_generation = 0u;
inline std::array<float, CASCADE_MTX_FLOATS> g_prev_mtx0{};
inline bool g_has_prev_mtx0 = false;

struct TimesliceCounters {
  uint64_t clears_skipped = 0u;
  uint64_t draws_skipped = 0u;
  uint64_t mtx_patched = 0u;
  uint64_t cascades_rendered = 0u;
  uint64_t camera_cuts = 0u;
};

struct TimesliceCounterState {
  TimesliceCounters frame;
  TimesliceCounters last_frame;
  TimesliceCounters total;
};

// Written by immediate-context hooks and read/reset on the present thread.
inline TimesliceCounterState g_counters;

inline std::atomic<ID3D11Resource*> g_cb_scene_buffer{nullptr};

struct DynamicSceneCbMap {
  bool active = false;
  ID3D11Resource* resource = nullptr;
  uint32_t subresource = 0u;
  uint32_t byte_width = 0u;
  void* real_data = nullptr;
  std::array<uint8_t, MAX_SCENE_CB_BYTES> staging{};
};

// Immediate-context Map/Unmap pairing only.
inline DynamicSceneCbMap g_dynamic_map;

inline void DrainDestroyedDsvs() {
  if (!g_has_destroyed_dsv.load(std::memory_order_acquire)) return;
  std::vector<ID3D11DepthStencilView*> destroyed;
  {
    const std::unique_lock lock(g_destroyed_dsv_mutex);
    destroyed.swap(g_destroyed_dsv_queue);
    g_has_destroyed_dsv.store(false, std::memory_order_release);
  }
  for (ID3D11DepthStencilView* view : destroyed) {
    if (view == nullptr) continue;
    for (uint32_t index = 0u; index < g_dsv_cache_count; ++index) {
      DsvCacheEntry& entry = g_dsv_cache[index];
      if (entry.view != view) continue;
      for (ID3D11DepthStencilView* slice_view : entry.per_slice_dsvs) {
        if (slice_view != nullptr) slice_view->Release();
      }
      if (g_current_dsv_index == static_cast<int32_t>(index)) {
        g_current_dsv_index = -1;
        g_current_dsv_skip.store(false, std::memory_order_relaxed);
      }
      entry = DsvCacheEntry{};
      break;
    }
  }
}

inline int32_t LookupOrClassifyDsv(ID3D11DepthStencilView* dsv) {
  if (dsv == nullptr) return -1;
  if (g_has_destroyed_dsv.load(std::memory_order_acquire)) DrainDestroyedDsvs();
  for (uint32_t index = 0u; index < g_dsv_cache_count; ++index) {
    if (g_dsv_cache[index].view == dsv) return static_cast<int32_t>(index);
  }
  DsvCacheEntry entry{};
  entry.view = dsv;
  D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
  dsv->GetDesc(&dsv_desc);
  entry.dsv_format = dsv_desc.Format;
  entry.dsv_flags = dsv_desc.Flags;
  const bool view_is_texture2d = dsv_desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D;
  const bool view_is_array = dsv_desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
  entry.view_is_array = view_is_array;
  entry.view_array_size = 1u;
  if (view_is_texture2d) {
    entry.mip_slice = dsv_desc.Texture2D.MipSlice;
  } else if (view_is_array) {
    entry.view_array_size =
        static_cast<uint8_t>(std::min<uint32_t>(dsv_desc.Texture2DArray.ArraySize, 0xFFu));
    entry.first_slice =
        static_cast<uint8_t>(std::min<uint32_t>(dsv_desc.Texture2DArray.FirstArraySlice, 0xFFu));
    entry.mip_slice = dsv_desc.Texture2DArray.MipSlice;
  }
  ID3D11Resource* resource = nullptr;
  dsv->GetResource(&resource);
  if (resource != nullptr) {
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    resource->GetType(&dimension);
    if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
      D3D11_TEXTURE2D_DESC texture_desc{};
      static_cast<ID3D11Texture2D*>(resource)->GetDesc(&texture_desc);
      const bool depth_format_ok =
          texture_desc.Format == DXGI_FORMAT_R32_TYPELESS || texture_desc.Format == DXGI_FORMAT_D32_FLOAT
          || texture_desc.Format == DXGI_FORMAT_R16_TYPELESS || texture_desc.Format == DXGI_FORMAT_D16_UNORM
          || texture_desc.Format == DXGI_FORMAT_R24G8_TYPELESS
          || texture_desc.Format == DXGI_FORMAT_D24_UNORM_S8_UINT;
      entry.tex_array_size = static_cast<uint8_t>(std::min<uint32_t>(texture_desc.ArraySize, 0xFFu));
      entry.width = texture_desc.Width;
      const bool square_shadow =
          texture_desc.Width == texture_desc.Height && texture_desc.Width >= 1024u && depth_format_ok;
      if (view_is_array && texture_desc.ArraySize >= 2u && texture_desc.ArraySize <= MAX_CASCADES
          && square_shadow && dsv_desc.Texture2DArray.ArraySize == 1u
          && dsv_desc.Texture2DArray.FirstArraySlice < MAX_CASCADES) {
        entry.slice = static_cast<int8_t>(dsv_desc.Texture2DArray.FirstArraySlice);
      }
      entry.is_full_array_csm = view_is_array && dsv_desc.Texture2DArray.ArraySize >= 2u
          && texture_desc.ArraySize >= 2u && texture_desc.ArraySize <= MAX_CASCADES && square_shadow;
      entry.is_square_shadow_diag = (view_is_texture2d || view_is_array) && square_shadow;
    }
    resource->Release();
  }
  uint32_t slot = g_dsv_cache_count;
  for (uint32_t index = 0u; index < g_dsv_cache_count; ++index) {
    if (g_dsv_cache[index].view == nullptr) {
      slot = index;
      break;
    }
  }
  if (slot >= g_dsv_cache_count) {
    if (g_dsv_cache_count >= DSV_CACHE_CAPACITY) {
      for (ID3D11DepthStencilView* slice_view : g_dsv_cache[0].per_slice_dsvs) {
        if (slice_view != nullptr) slice_view->Release();
      }
      slot = 0u;
    } else {
      g_dsv_cache_count += 1u;
    }
  }
  g_dsv_cache[slot] = entry;
  return static_cast<int32_t>(slot);
}

inline void OnNativeBindDsv(ID3D11DepthStencilView* dsv) {
  if (dsv == nullptr || (!IsActive() && !falcom_opt::g_diag_enabled.load(std::memory_order_relaxed))) {
    g_current_dsv_index = -1;
    g_current_dsv_skip.store(false, std::memory_order_relaxed);
    return;
  }
  const int32_t index = LookupOrClassifyDsv(dsv);
  g_current_dsv_index = index;
  bool skip = false;
  if (IsActive() && index >= 0) {
    const auto& entry = g_dsv_cache[static_cast<uint32_t>(index)];
    if (entry.slice >= 1 && entry.slice < static_cast<int8_t>(MAX_CASCADES)) {
      skip = g_cascades[static_cast<uint32_t>(entry.slice)].should_skip_this_frame;
    }
  }
  g_current_dsv_skip.store(skip, std::memory_order_relaxed);
}

inline bool OnNativeClearDsv(ID3D11DeviceContext* ctx, ID3D11DepthStencilView* dsv, UINT clear_flags, FLOAT depth,
                             UINT8 stencil, ClearDepthStencilViewFn orig_clear) {
  if (dsv == nullptr || (!IsActive() && !falcom_opt::g_diag_enabled.load(std::memory_order_relaxed))) return false;
  const int32_t index = LookupOrClassifyDsv(dsv);
  if (index < 0) return false;
  DsvCacheEntry& entry = g_dsv_cache[static_cast<uint32_t>(index)];
  if (entry.is_square_shadow_diag) {
    entry.frame_clears += 1u;
  }
  if (!IsActive()) return false;
  if (entry.slice >= 0 && entry.slice < static_cast<int8_t>(MAX_CASCADES)) {
    auto& cascade = g_cascades[static_cast<uint32_t>(entry.slice)];
    if (entry.slice >= 1 && cascade.should_skip_this_frame) {
      cascade.skipped_this_frame = true;
      g_counters.frame.clears_skipped += 1u;
      return true;
    }
    cascade.rendered_this_frame = true;
    g_counters.frame.cascades_rendered += 1u;
    return false;
  }
  if (entry.is_full_array_csm && ctx != nullptr && orig_clear != nullptr) {
    const uint32_t first = entry.first_slice;
    const uint32_t end = std::min<uint32_t>(first + entry.view_array_size, MAX_CASCADES);
    bool any_skipped = false;
    for (uint32_t slice = first; slice < end; ++slice) {
      if (slice >= 1u && g_cascades[slice].should_skip_this_frame) {
        any_skipped = true;
        break;
      }
    }
    if (!any_skipped) {
      for (uint32_t slice = first; slice < end; ++slice) {
        g_cascades[slice].rendered_this_frame = true;
        g_counters.frame.cascades_rendered += 1u;
      }
      return false;
    }
    bool all_ready = true;
    for (uint32_t slice = first; slice < end; ++slice) {
      if (slice >= 1u && g_cascades[slice].should_skip_this_frame) continue;
      if (entry.per_slice_dsvs[slice] != nullptr) continue;
      ID3D11Device* device = nullptr;
      ctx->GetDevice(&device);
      ID3D11Resource* resource = nullptr;
      dsv->GetResource(&resource);
      if (device != nullptr && resource != nullptr) {
        D3D11_DEPTH_STENCIL_VIEW_DESC slice_desc{};
        slice_desc.Format = entry.dsv_format;
        slice_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        slice_desc.Flags = entry.dsv_flags;
        slice_desc.Texture2DArray.MipSlice = entry.mip_slice;
        slice_desc.Texture2DArray.FirstArraySlice = slice;
        slice_desc.Texture2DArray.ArraySize = 1u;
        if (FAILED(device->CreateDepthStencilView(resource, &slice_desc, &entry.per_slice_dsvs[slice]))) {
          entry.per_slice_dsvs[slice] = nullptr;
        }
      }
      if (resource != nullptr) resource->Release();
      if (device != nullptr) device->Release();
      if (entry.per_slice_dsvs[slice] == nullptr) {
        all_ready = false;
        break;
      }
    }
    if (!all_ready) return false;
    for (uint32_t slice = first; slice < end; ++slice) {
      if (slice >= 1u && g_cascades[slice].should_skip_this_frame) {
        g_cascades[slice].skipped_this_frame = true;
        g_counters.frame.clears_skipped += 1u;
      } else {
        orig_clear(ctx, entry.per_slice_dsvs[slice], clear_flags, depth, stencil);
        g_cascades[slice].rendered_this_frame = true;
        g_counters.frame.cascades_rendered += 1u;
      }
    }
    return true;
  }
  return false;
}

inline bool ShouldSkipCurrentDraw(bool count_non_skipped_diag = true) {
  const bool skip = g_current_dsv_skip.load(std::memory_order_relaxed) && IsActive();
  if ((skip || count_non_skipped_diag) && g_current_dsv_index >= 0
      && g_current_dsv_index < static_cast<int32_t>(g_dsv_cache_count)
      && g_dsv_cache[static_cast<uint32_t>(g_current_dsv_index)].is_square_shadow_diag) {
    g_dsv_cache[static_cast<uint32_t>(g_current_dsv_index)].frame_draws += 1u;
  }
  if (!skip) return false;
  g_counters.frame.draws_skipped += 1u;
  return true;
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  if (g_layout_ready.load(std::memory_order_acquire)) return;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  namespace dxbc = falcom_world::dxbc;
  bool found = false;
  SceneCbLayout discovered{};
  for (uint32_t index = 0u; index < subobject_count && !found; ++index) {
    const auto& subobject = subobjects[index];
    if (subobject.type != reshade::api::pipeline_subobject_type::pixel_shader || subobject.count == 0u
        || subobject.data == nullptr) {
      continue;
    }
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const auto reflection = dxbc::Parse(desc->code, desc->code_size);
    if (!reflection.valid || reflection.program_type != 0xFFFFu) continue;
    const dxbc::ConstantBuffer* scene_cb = reflection.FindConstantBuffer("cb_scene", dxbc::kInputCBuffer);
    if (scene_cb == nullptr) {
      for (const auto& buffer : reflection.constant_buffers) {
        if (buffer.type != dxbc::kInputCBuffer) continue;
        for (const auto& variable : buffer.variables) {
          if (variable.name == "shadowMtx_g") {
            scene_cb = &buffer;
            break;
          }
        }
        if (scene_cb != nullptr) break;
      }
    }
    if (scene_cb == nullptr) continue;
    const dxbc::Variable* shadow_mtx = nullptr;
    for (const auto& variable : scene_cb->variables) {
      if (variable.name == "shadowMtx_g") {
        shadow_mtx = &variable;
        break;
      }
    }
    if (shadow_mtx == nullptr) continue;
    if (shadow_mtx->size < 128u || shadow_mtx->size > 256u || (shadow_mtx->size % CASCADE_MTX_BYTES) != 0u) continue;
    const uint32_t cascade_count = shadow_mtx->size / CASCADE_MTX_BYTES;
    if (cascade_count < 2u || cascade_count > MAX_CASCADES) continue;
    if (scene_cb->size == 0u || shadow_mtx->offset + shadow_mtx->size > scene_cb->size) continue;
    discovered = SceneCbLayout{
        .mtx_byte_offset = shadow_mtx->offset,
        .cascade_count = cascade_count,
        .cb_min_bytes = scene_cb->size,
        .valid = true,
    };
    found = true;
  }
  if (!found) return;
  const std::unique_lock lock(g_layout_state.mutex);
  if (!g_layout_state.layout.valid) {
    g_layout_state.layout = discovered;
    g_layout_snapshot = discovered;
    g_layout_ready.store(true, std::memory_order_release);
  }
}

inline bool IsSceneCbCandidate(ID3D11Resource* resource) {
  if (resource == nullptr || !IsActive()) return false;
  ID3D11Resource* locked = g_cb_scene_buffer.load(std::memory_order_relaxed);
  if (locked != nullptr) return resource == locked;
  if (!g_layout_ready.load(std::memory_order_acquire)) return false;
  const SceneCbLayout& layout = g_layout_snapshot;
  if (!layout.valid) return false;
  D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  resource->GetType(&dimension);
  if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER) return false;
  D3D11_BUFFER_DESC desc{};
  static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
  return (desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0u && desc.ByteWidth >= layout.cb_min_bytes
         && desc.ByteWidth <= MAX_SCENE_CB_BYTES;
}

inline const void* MaybePatchSceneCb(ID3D11Resource* resource, uint32_t byte_width, const void* src_data) {
  if (resource == nullptr || src_data == nullptr || !IsActive()) return src_data;
  ID3D11Resource* locked = g_cb_scene_buffer.load(std::memory_order_relaxed);
  if (locked != nullptr && resource != locked) return src_data;
  if (!g_layout_ready.load(std::memory_order_acquire)) return src_data;
  const SceneCbLayout& layout = g_layout_snapshot;
  if (!layout.valid) return src_data;
  if (byte_width == 0u) {
    if (!IsSceneCbCandidate(resource)) return src_data;
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    resource->GetType(&dimension);
    if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER) return src_data;
    D3D11_BUFFER_DESC desc{};
    static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
    byte_width = desc.ByteWidth;
  }
  if (byte_width < layout.cb_min_bytes || byte_width > MAX_SCENE_CB_BYTES) return src_data;
  const uint32_t required_bytes = layout.mtx_byte_offset + layout.cascade_count * CASCADE_MTX_BYTES;
  if (required_bytes > byte_width) return src_data;
  const auto* data = static_cast<const uint8_t*>(src_data);
  std::array<float, CASCADE_MTX_FLOATS> mtx0{};
  std::memcpy(mtx0.data(), data + layout.mtx_byte_offset, CASCADE_MTX_BYTES);
  if (locked == nullptr) {
    bool finite = true;
    for (const float value : mtx0) {
      if (!std::isfinite(value)) {
        finite = false;
        break;
      }
    }
    const bool matrix_ok = finite && std::abs(mtx0[15] - 1.f) < 1e-3f && std::abs(mtx0[0]) > 1e-6f
                           && std::abs(mtx0[5]) > 1e-6f && std::abs(mtx0[10]) > 1e-6f;
    if (!matrix_ok) return src_data;
    g_cb_scene_buffer.store(resource, std::memory_order_relaxed);
    locked = resource;
  }
  bool non_finite = false;
  for (const float value : mtx0) {
    if (!std::isfinite(value)) {
      non_finite = true;
      break;
    }
  }
  bool camera_cut = non_finite;
  if (non_finite) {
    g_has_prev_mtx0 = false;
  } else {
    if (g_has_prev_mtx0) {
      float max_delta = 0.f;
      max_delta = std::max(max_delta, std::abs(mtx0[3] - g_prev_mtx0[3]));
      max_delta = std::max(max_delta, std::abs(mtx0[7] - g_prev_mtx0[7]));
      max_delta = std::max(max_delta, std::abs(mtx0[11] - g_prev_mtx0[11]));
      max_delta = std::max(max_delta, std::abs(mtx0[12] - g_prev_mtx0[12]));
      max_delta = std::max(max_delta, std::abs(mtx0[13] - g_prev_mtx0[13]));
      max_delta = std::max(max_delta, std::abs(mtx0[14] - g_prev_mtx0[14]));
      camera_cut = max_delta > CAMERA_CUT_DELTA_THRESHOLD;
    }
    g_prev_mtx0 = mtx0;
    g_has_prev_mtx0 = true;
  }
  if (camera_cut) {
    g_warmup_frames = CAMERA_CUT_WARMUP_FRAMES;
    g_counters.frame.camera_cuts += 1u;
    for (auto& cascade : g_cascades) {
      cascade.should_skip_this_frame = false;
    }
  }
  bool needs_patch = false;
  for (uint32_t cascade_index = 1u; cascade_index < layout.cascade_count; ++cascade_index) {
    const auto& cascade = g_cascades[cascade_index];
    if (cascade.should_skip_this_frame && cascade.has_latched_mtx) {
      needs_patch = true;
      break;
    }
  }
  if (needs_patch) {
    std::memcpy(g_cb_patch_scratch.data(), src_data, byte_width);
  }
  for (uint32_t cascade_index = 0u; cascade_index < layout.cascade_count; ++cascade_index) {
    const uint32_t mtx_offset = layout.mtx_byte_offset + cascade_index * CASCADE_MTX_BYTES;
    auto& cascade = g_cascades[cascade_index];
    if (cascade_index >= 1u && cascade.should_skip_this_frame && cascade.has_latched_mtx) {
      if (needs_patch) {
        std::memcpy(g_cb_patch_scratch.data() + mtx_offset, cascade.latched_mtx.data(), CASCADE_MTX_BYTES);
        g_counters.frame.mtx_patched += 1u;
      }
    } else {
      std::memcpy(cascade.latched_mtx.data(), data + mtx_offset, CASCADE_MTX_BYTES);
      cascade.has_latched_mtx = true;
    }
  }
  return needs_patch ? g_cb_patch_scratch.data() : src_data;
}

inline void* BeginDynamicSceneCbMap(ID3D11Resource* resource, uint32_t subresource,
                                    D3D11_MAPPED_SUBRESOURCE* mapped) {
  if (resource == nullptr || mapped == nullptr || mapped->pData == nullptr || !IsActive()
      || g_dynamic_map.active || !IsSceneCbCandidate(resource)) {
    return nullptr;
  }
  D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
  resource->GetType(&dimension);
  if (dimension != D3D11_RESOURCE_DIMENSION_BUFFER) return nullptr;
  D3D11_BUFFER_DESC desc{};
  static_cast<ID3D11Buffer*>(resource)->GetDesc(&desc);
  if (desc.ByteWidth == 0u || desc.ByteWidth > MAX_SCENE_CB_BYTES) return nullptr;
  g_dynamic_map.active = true;
  g_dynamic_map.resource = resource;
  g_dynamic_map.subresource = subresource;
  g_dynamic_map.byte_width = desc.ByteWidth;
  g_dynamic_map.real_data = mapped->pData;
  return g_dynamic_map.staging.data();
}

inline bool HasPendingDynamicMap(ID3D11Resource* resource, uint32_t subresource) {
  return g_dynamic_map.active && g_dynamic_map.resource == resource && g_dynamic_map.subresource == subresource;
}

inline void FinishDynamicSceneCbMap(ID3D11Resource* resource, uint32_t subresource) {
  if (!HasPendingDynamicMap(resource, subresource)) return;
  const void* effective_src = g_dynamic_map.staging.data();
  if (IsActive()) {
    effective_src = MaybePatchSceneCb(resource, g_dynamic_map.byte_width, g_dynamic_map.staging.data());
  }
  if (g_dynamic_map.real_data != nullptr) {
    std::memcpy(g_dynamic_map.real_data, effective_src, g_dynamic_map.byte_width);
  }
  g_dynamic_map.active = false;
  g_dynamic_map.resource = nullptr;
  g_dynamic_map.subresource = 0u;
  g_dynamic_map.byte_width = 0u;
  g_dynamic_map.real_data = nullptr;
}

inline void OnDestroyResourceView(reshade::api::device* /*device*/, reshade::api::resource_view view) {
  if (view.handle == 0u) return;
  auto* native_dsv =
      reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(view.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_dsv == nullptr) return;
  const std::unique_lock lock(g_destroyed_dsv_mutex);
  g_destroyed_dsv_queue.push_back(native_dsv);
  g_has_destroyed_dsv.store(true, std::memory_order_release);
}

inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource) {
  if (resource.handle == 0u) return;
  auto* native_resource =
      reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(resource.handle));  // NOLINT(performance-no-int-to-ptr)
  if (g_cb_scene_buffer.load(std::memory_order_relaxed) == native_resource) {
    g_cb_scene_buffer.store(nullptr, std::memory_order_relaxed);
  }
  if (g_dynamic_map.active && g_dynamic_map.resource == native_resource) {
    g_dynamic_map.active = false;
    g_dynamic_map.resource = nullptr;
    g_dynamic_map.subresource = 0u;
    g_dynamic_map.byte_width = 0u;
    g_dynamic_map.real_data = nullptr;
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  {
    const std::unique_lock lock(g_layout_state.mutex);
    g_layout_ready.store(false, std::memory_order_release);
    g_layout_snapshot = SceneCbLayout{};
    g_layout_state.layout = SceneCbLayout{};
  }
  for (uint32_t index = 0u; index < g_dsv_cache_count; ++index) {
    for (ID3D11DepthStencilView* slice_view : g_dsv_cache[index].per_slice_dsvs) {
      if (slice_view != nullptr) slice_view->Release();
    }
    g_dsv_cache[index] = DsvCacheEntry{};
  }
  g_dsv_cache_count = 0u;
  {
    const std::unique_lock lock(g_destroyed_dsv_mutex);
    g_destroyed_dsv_queue.clear();
    g_has_destroyed_dsv.store(false, std::memory_order_release);
  }
  g_current_dsv_index = -1;
  g_cb_scene_buffer.store(nullptr, std::memory_order_relaxed);
  g_current_dsv_skip.store(false, std::memory_order_relaxed);
  for (auto& cascade : g_cascades) {
    cascade = CascadeState{};
  }
  g_frame_index = 0u;
  g_warmup_frames = INITIAL_WARMUP_FRAMES;
  g_seen_mode_generation = g_mode_generation.load(std::memory_order_acquire);
  g_prev_mtx0 = {};
  g_has_prev_mtx0 = false;
  g_counters = TimesliceCounterState{};
  g_dynamic_map.active = false;
  g_dynamic_map.resource = nullptr;
  g_dynamic_map.subresource = 0u;
  g_dynamic_map.byte_width = 0u;
  g_dynamic_map.real_data = nullptr;
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  if (g_has_destroyed_dsv.load(std::memory_order_acquire)) DrainDestroyedDsvs();
  SyncMode();
  const uint32_t mode = g_mode.load(std::memory_order_relaxed);
  const uint32_t generation = g_mode_generation.load(std::memory_order_acquire);
  if (generation != g_seen_mode_generation) {
    g_seen_mode_generation = generation;
    g_warmup_frames = INITIAL_WARMUP_FRAMES;
    for (auto& cascade : g_cascades) {
      cascade.has_latched_mtx = false;
      cascade.should_skip_this_frame = false;
    }
  }
  const SceneCbLayout layout =
      (g_layout_ready.load(std::memory_order_acquire) ? g_layout_snapshot : SceneCbLayout{});
  g_counters.last_frame = g_counters.frame;
  g_counters.total.draws_skipped += g_counters.frame.draws_skipped;
  g_counters.total.clears_skipped += g_counters.frame.clears_skipped;
  g_counters.total.mtx_patched += g_counters.frame.mtx_patched;
  g_counters.total.cascades_rendered += g_counters.frame.cascades_rendered;
  g_counters.total.camera_cuts += g_counters.frame.camera_cuts;
  g_counters.frame = TimesliceCounters{};
  const TimesliceCounters last_frame = g_counters.last_frame;
  const TimesliceCounters total = g_counters.total;
  for (auto& cascade : g_cascades) {
    cascade.skipped_this_frame = false;
    cascade.rendered_this_frame = false;
  }
  g_frame_index += 1u;
  const bool warmup = g_warmup_frames > 0u;
  for (uint32_t slice = 0u; slice < MAX_CASCADES; ++slice) {
    bool skip = false;
    if (mode != 0u && !warmup && slice >= 1u && slice < layout.cascade_count
        && g_cascades[slice].has_latched_mtx) {
      uint32_t period = 1u;
      uint32_t phase = 0u;
      if (mode == 1u) {
        switch (slice) {
          case 1u:
            period = 2u;
            phase = 0u;
            break;
          case 2u:
            period = 4u;
            phase = 1u;
            break;
          case 3u:
            period = 4u;
            phase = 3u;
            break;
          default:
            break;
        }
      } else if (mode == 2u) {
        switch (slice) {
          case 1u:
            period = 3u;
            phase = 0u;
            break;
          case 2u:
            period = 6u;
            phase = 1u;
            break;
          case 3u:
            period = 6u;
            phase = 4u;
            break;
          default:
            break;
        }
      }
      skip = (g_frame_index % period) != phase;
    }
    g_cascades[slice].should_skip_this_frame = skip;
  }
  if (g_warmup_frames > 0u) {
    g_warmup_frames -= 1u;
  }
  for (uint32_t index = 0u; index < g_dsv_cache_count; ++index) {
    DsvCacheEntry& entry = g_dsv_cache[index];
    entry.last_frame_clears = entry.frame_clears;
    entry.last_frame_draws = entry.frame_draws;
    entry.frame_clears = 0u;
    entry.frame_draws = 0u;
  }
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  const char* mode_text = "off";
  if (mode == 1u) {
    mode_text = "balanced";
  } else if (mode == 2u) {
    mode_text = "aggressive";
  }
  const bool cb_locked = g_cb_scene_buffer.load(std::memory_order_relaxed) != nullptr;
  std::string dsv_diag;
  uint32_t dsv_diag_count = 0u;
  for (uint32_t index = 0u; index < g_dsv_cache_count && dsv_diag_count < 8u; ++index) {
    const DsvCacheEntry& entry = g_dsv_cache[index];
    if (entry.view == nullptr || !entry.is_square_shadow_diag) continue;
    if (entry.last_frame_clears == 0u && entry.last_frame_draws == 0u) continue;
    if (!dsv_diag.empty()) dsv_diag += " ";
    dsv_diag += std::format("[{} a={} s={}/{} w={} clr={} drw={}]", (entry.view_is_array ? "2DA" : "2D"),
                            entry.view_array_size, entry.first_slice, entry.tex_array_size, entry.width,
                            entry.last_frame_clears, entry.last_frame_draws);
    dsv_diag_count += 1u;
  }
  if (dsv_diag.empty()) dsv_diag = "none";
  const std::string section = std::format(
      "[shadow_timeslice]\n"
      "shadow_timeslice_mode: {}\n"
      "cb_layout: offset={} cascades={} cb_min_bytes={} cb_locked={}\n"
      "last_frame: clears_skipped={} draws_skipped={} mtx_patched={} cascades_rendered={}\n"
      "total: draws_skipped={} clears_skipped={} camera_cuts={}\n"
      "dsv_diag: {}",
      mode_text, layout.mtx_byte_offset, layout.cascade_count, layout.cb_min_bytes, (cb_locked ? "yes" : "no"),
      last_frame.clears_skipped, last_frame.draws_skipped, last_frame.mtx_patched, last_frame.cascades_rendered,
      total.draws_skipped, total.clears_skipped, total.camera_cuts, dsv_diag);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.shadow_timeslice_section = section;
}

}  // namespace falcom_opt::shadow_timeslice
