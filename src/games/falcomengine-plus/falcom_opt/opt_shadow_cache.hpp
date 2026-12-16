#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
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
#include "../world/contract/dxbc_reflect.hpp"
#include "./opt_report.hpp"

namespace falcom_opt::shadow_cache {

inline float g_enabled_setting = 1.f;
inline std::atomic<bool> g_enabled{true};
inline std::atomic<uint32_t> g_pending_map_count{0u};

inline void SyncEnabled() {
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
}

inline constexpr uint64_t MAX_TRACKED_BUFFER_BYTES = 4096u;
inline constexpr uint64_t FNV1A_OFFSET_BASIS = 0xCBF29CE484222325ull;
inline constexpr uint64_t FNV1A_PRIME = 0x100000001B3ull;

inline uint64_t HashFnv1a64(const void* data, uint64_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  uint64_t hash = FNV1A_OFFSET_BASIS;
  for (uint64_t index = 0u; index < size; ++index) {
    hash ^= static_cast<uint64_t>(bytes[index]);
    hash *= FNV1A_PRIME;
  }
  return hash;
}

struct ShadowCachePipelineState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, bool> classified;
  std::unordered_map<uint64_t, bool> active;
  std::vector<uint32_t> stitch_hashes;
};

inline ShadowCachePipelineState g_pipelines;

struct PendingMap {
  const void* data = nullptr;
  uint64_t size = 0u;
};

struct ShadowCacheResourceState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, uint64_t> hashes;
  std::unordered_map<uint64_t, PendingMap> pending_maps;
  std::unordered_map<uint64_t, uint64_t> write_generations;
};

inline ShadowCacheResourceState g_resources;

struct ShadowCacheKey {
  ID3D11Resource* dsv_res = nullptr;
  uint32_t dsv_subresource = 0u;
  bool operator==(const ShadowCacheKey&) const = default;
};

struct ShadowCacheKeyHash {
  size_t operator()(const ShadowCacheKey& key) const {
    const uint64_t pointer = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(key.dsv_res));
    return static_cast<size_t>(pointer ^ (static_cast<uint64_t>(key.dsv_subresource) * 0x9E3779B97F4A7C15ull));
  }
};

struct ShadowCacheEntry {
  ID3D11Texture2D* cache_tex = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  ID3D11Resource* srv_res = nullptr;
  uint64_t srv_write_gen = 0u;
  uint64_t cb1_hash = 0u;
  bool create_failed = false;
  bool populated = false;
};

struct ShadowCacheState {
  mutable std::shared_mutex mutex;
  std::unordered_map<ShadowCacheKey, ShadowCacheEntry, ShadowCacheKeyHash> entries;
};

inline ShadowCacheState g_cache;

struct ShadowCacheCounters {
  uint64_t hits = 0u;
  uint64_t misses = 0u;
  uint64_t uncached = 0u;
};

struct ShadowCacheCounterState {
  mutable std::shared_mutex mutex;
  ShadowCacheCounters frame;
  ShadowCacheCounters last_frame;
  ShadowCacheCounters total;
};

inline ShadowCacheCounterState g_counters;

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  // D3D11 input layouts arrive as pipelines carrying vertex shader bytecode; they are never bound as shaders.
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  namespace dxbc = falcom_world::dxbc;
  const reshade::api::shader_desc* desc = nullptr;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    if (subobject.type != reshade::api::pipeline_subobject_type::pixel_shader || subobject.count == 0u
        || subobject.data == nullptr) {
      continue;
    }
    const auto* candidate = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (candidate->code == nullptr || candidate->code_size == 0u) continue;
    desc = candidate;
    break;
  }
  if (desc == nullptr) return;
  const auto reflection = dxbc::Parse(desc->code, desc->code_size);
  if (!reflection.valid || reflection.program_type != 0xFFFFu) return;
  if (reflection.has_discard || reflection.outputs.size() != 1u
      || reflection.outputs[0].semantic != "SV_Depth") {
    return;
  }
  uint32_t tex_srv_count = 0u;
  uint32_t cbv_count = 0u;
  for (const auto& resource : reflection.resources) {
    if (resource.type == dxbc::kInputTexture) tex_srv_count += 1u;
    if (resource.type == dxbc::kInputCBuffer) cbv_count += 1u;
  }
  if (tex_srv_count != 1u || cbv_count != 1u
      || reflection.FindResource(dxbc::kInputTexture, 0u) == nullptr
      || reflection.FindResource(dxbc::kInputCBuffer, 1u) == nullptr) {
    return;
  }
  const uint32_t shader_hash =
      renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(desc->code), desc->code_size);
  const std::unique_lock lock(g_pipelines.mutex);
  g_pipelines.classified.insert_or_assign(info->pipeline.handle, true);
  if (std::find(g_pipelines.stitch_hashes.begin(), g_pipelines.stitch_hashes.end(), shader_hash)
      == g_pipelines.stitch_hashes.end()) {
    g_pipelines.stitch_hashes.push_back(shader_hash);
  }
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  const std::unique_lock lock(g_pipelines.mutex);
  g_pipelines.classified.erase(pipeline.handle);
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (!g_enabled.load(std::memory_order_relaxed)) return;
  if (cmd_list == nullptr
      || static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) == 0u) {
    return;
  }
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_pipelines.mutex);
  bool is_stitch = false;
  if (pipeline.handle != 0u) {
    if (const auto it = g_pipelines.classified.find(pipeline.handle); it != g_pipelines.classified.end()) {
      is_stitch = it->second;
    }
  }
  g_pipelines.active.insert_or_assign(native_key, is_stitch);
}

inline bool OnUpdateBufferRegion(reshade::api::device* /*device*/, const void* data, reshade::api::resource dest,
                                 uint64_t dest_offset, uint64_t size) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  if (data == nullptr || dest.handle == 0u) return false;
  auto* native_buffer = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(dest.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_buffer == nullptr) return false;
  // ReShade reports a null destination box as UINT64_MAX size; resolve the buffer's actual byte width.
  D3D11_BUFFER_DESC desc = {};
  native_buffer->GetDesc(&desc);
  const uint64_t buffer_size = desc.ByteWidth;
  if (buffer_size == 0u || buffer_size > MAX_TRACKED_BUFFER_BYTES) return false;
  const uint64_t effective_size = (size == UINT64_MAX ? buffer_size : size);
  if (effective_size == 0u || dest_offset > buffer_size || effective_size > buffer_size - dest_offset) return false;
  const uint64_t hash = HashFnv1a64(data, effective_size);
  const std::unique_lock lock(g_resources.mutex);
  g_resources.hashes.insert_or_assign(dest.handle, hash);
  return false;
}

inline void OnMapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource,
                              uint64_t /*offset*/, uint64_t /*size*/, reshade::api::map_access access, void** data) {
  if (!g_enabled.load(std::memory_order_relaxed)) return;
  if (resource.handle == 0u || data == nullptr || *data == nullptr) return;
  if (access != reshade::api::map_access::write_discard && access != reshade::api::map_access::write_only) return;
  auto* native_buffer = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(resource.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_buffer == nullptr) return;
  // ReShade reports UINT64_MAX for D3D11 buffer maps; resolve the buffer's actual byte width.
  D3D11_BUFFER_DESC desc = {};
  native_buffer->GetDesc(&desc);
  const uint64_t buffer_size = desc.ByteWidth;
  if (buffer_size == 0u || buffer_size > MAX_TRACKED_BUFFER_BYTES) return;
  const std::unique_lock lock(g_resources.mutex);
  g_resources.pending_maps.insert_or_assign(resource.handle, PendingMap{.data = *data, .size = buffer_size});
  g_pending_map_count.store(static_cast<uint32_t>(g_resources.pending_maps.size()), std::memory_order_relaxed);
}

inline void OnUnmapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource) {
  if (!g_enabled.load(std::memory_order_relaxed) && g_pending_map_count.load(std::memory_order_relaxed) == 0u) {
    return;
  }
  if (resource.handle == 0u) return;
  const void* mapped_data = nullptr;
  uint64_t mapped_size = 0u;
  {
    const std::unique_lock lock(g_resources.mutex);
    if (const auto it = g_resources.pending_maps.find(resource.handle); it != g_resources.pending_maps.end()) {
      mapped_data = it->second.data;
      mapped_size = it->second.size;
      g_resources.pending_maps.erase(it);
      g_pending_map_count.store(static_cast<uint32_t>(g_resources.pending_maps.size()), std::memory_order_relaxed);
    }
  }
  if (mapped_data == nullptr || mapped_size == 0u || mapped_size > MAX_TRACKED_BUFFER_BYTES) return;
  const uint64_t hash = HashFnv1a64(mapped_data, mapped_size);
  const std::unique_lock lock(g_resources.mutex);
  g_resources.hashes.insert_or_assign(resource.handle, hash);
}

inline void OnBindRenderTargetsAndDepthStencil(reshade::api::command_list* /*cmd_list*/, uint32_t /*count*/,
                                               const reshade::api::resource_view* /*rtvs*/,
                                               reshade::api::resource_view dsv) {
  if (!g_enabled.load(std::memory_order_relaxed)) return;
  if (dsv.handle == 0u) return;
  auto* native_dsv = reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(dsv.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_dsv == nullptr) return;
  ID3D11Resource* resource = nullptr;
  native_dsv->GetResource(&resource);
  if (resource == nullptr) return;
  const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(resource));
  resource->Release();
  const std::unique_lock lock(g_resources.mutex);
  g_resources.write_generations[key] += 1u;
}

inline bool OnClearDepthStencilView(reshade::api::command_list* /*cmd_list*/, reshade::api::resource_view dsv,
                                    const float* /*depth*/, const uint8_t* /*stencil*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  if (dsv.handle != 0u) {
    auto* native_dsv = reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(dsv.handle));  // NOLINT(performance-no-int-to-ptr)
    if (native_dsv != nullptr) {
      ID3D11Resource* resource = nullptr;
      native_dsv->GetResource(&resource);
      if (resource != nullptr) {
        const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(resource));
        resource->Release();
        const std::unique_lock lock(g_resources.mutex);
        g_resources.write_generations[key] += 1u;
      }
    }
  }
  return false;
}

inline bool OnCopyResource(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                           reshade::api::resource dest) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  if (dest.handle != 0u) {
    const std::unique_lock lock(g_resources.mutex);
    g_resources.write_generations[dest.handle] += 1u;
  }
  return false;
}

inline bool OnCopyTextureRegion(reshade::api::command_list* /*cmd_list*/, reshade::api::resource /*source*/,
                                uint32_t /*source_subresource*/, const reshade::api::subresource_box* /*source_box*/,
                                reshade::api::resource dest, uint32_t /*dest_subresource*/,
                                const reshade::api::subresource_box* /*dest_box*/, reshade::api::filter_mode /*filter*/) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  if (dest.handle != 0u) {
    const std::unique_lock lock(g_resources.mutex);
    g_resources.write_generations[dest.handle] += 1u;
  }
  return false;
}

inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource) {
  if (resource.handle == 0u) return;
  const uint64_t key = resource.handle;
  std::vector<ID3D11Texture2D*> textures;
  {
    const std::unique_lock lock(g_resources.mutex);
    g_resources.hashes.erase(key);
    g_resources.pending_maps.erase(key);
    g_resources.write_generations.erase(key);
    g_pending_map_count.store(static_cast<uint32_t>(g_resources.pending_maps.size()), std::memory_order_relaxed);
  }
  {
    const std::unique_lock lock(g_cache.mutex);
    for (auto it = g_cache.entries.begin(); it != g_cache.entries.end();) {
      const auto& [cache_key, entry] = *it;
      const uint64_t dsv_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cache_key.dsv_res));
      const uint64_t srv_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(entry.srv_res));
      if (dsv_key == key || srv_key == key) {
        if (entry.cache_tex != nullptr) {
          textures.push_back(entry.cache_tex);
        }
        it = g_cache.entries.erase(it);
      } else {
        ++it;
      }
    }
  }
  for (auto* texture : textures) {
    if (texture != nullptr) {
      texture->Release();
    }
  }
}

template <typename IssueDraw>
inline bool ApplyShadowStitchDraw(reshade::api::command_list* cmd_list, IssueDraw&& issue_draw) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  if (cmd_list == nullptr) return false;
  const uint64_t native_key = cmd_list->get_native();
  bool is_stitch = false;
  {
    const std::shared_lock lock(g_pipelines.mutex);
    if (const auto it = g_pipelines.active.find(native_key); it != g_pipelines.active.end()) {
      is_stitch = it->second;
    }
  }
  if (!is_stitch) return false;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_key));  // NOLINT(performance-no-int-to-ptr)
  if (ctx == nullptr) return false;

  ID3D11RenderTargetView* rtvs[2] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  ID3D11ShaderResourceView* srv0 = nullptr;
  ID3D11Buffer* cb1 = nullptr;
  ctx->OMGetRenderTargets(2u, rtvs, &dsv);
  ctx->PSGetShaderResources(0u, 1u, &srv0);
  ctx->PSGetConstantBuffers(1u, 1u, &cb1);

  ID3D11Resource* dsv_res = nullptr;
  ID3D11Resource* srv_res = nullptr;
  ID3D11Texture2D* snapshot_tex = nullptr;
  const auto release = [](IUnknown* pointer) {
    if (pointer != nullptr) {
      pointer->Release();
    }
  };
  const auto cleanup = [&]() {
    release(snapshot_tex);
    release(srv_res);
    release(dsv_res);
    release(cb1);
    release(srv0);
    release(dsv);
    release(rtvs[0]);
    release(rtvs[1]);
  };

  if (dsv == nullptr || srv0 == nullptr || cb1 == nullptr) {
    cleanup();
    return false;
  }
  dsv->GetResource(&dsv_res);
  srv0->GetResource(&srv_res);

  D3D11_TEXTURE2D_DESC dsv_tex_desc = {};
  D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
  dsv->GetDesc(&dsv_desc);
  uint32_t dsv_subresource = 0u;
  bool target_ok = false;
  if (dsv_res != nullptr && srv_res != nullptr) {
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    dsv_res->GetType(&dim);
    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
      static_cast<ID3D11Texture2D*>(dsv_res)->GetDesc(&dsv_tex_desc);
      if (dsv_tex_desc.Width == dsv_tex_desc.Height && dsv_tex_desc.Width >= 1024u
          && (dsv_desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D
              || dsv_desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY)) {
        uint32_t first_slice = 0u;
        uint32_t mip_slice = 0u;
        if (dsv_desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D) {
          mip_slice = dsv_desc.Texture2D.MipSlice;
        } else {
          first_slice = dsv_desc.Texture2DArray.FirstArraySlice;
          mip_slice = dsv_desc.Texture2DArray.MipSlice;
        }
        dsv_subresource = first_slice * dsv_tex_desc.MipLevels + mip_slice;
        target_ok = true;
      }
    }
  }
  if (!target_ok) {
    cleanup();
    return false;
  }

  bool strip_dummy_rtv = false;
  if (rtvs[0] != nullptr && rtvs[1] == nullptr) {
    ID3D11Resource* rtv_res = nullptr;
    rtvs[0]->GetResource(&rtv_res);
    if (rtv_res != nullptr) {
      D3D11_RESOURCE_DIMENSION rtv_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      rtv_res->GetType(&rtv_dim);
      if (rtv_dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC rtv_tex_desc = {};
        static_cast<ID3D11Texture2D*>(rtv_res)->GetDesc(&rtv_tex_desc);
        strip_dummy_rtv = rtv_tex_desc.Format == DXGI_FORMAT_R8_UNORM
            && rtv_tex_desc.Width == dsv_tex_desc.Width && rtv_tex_desc.Height == dsv_tex_desc.Height;
      }
      rtv_res->Release();
    }
  }
  const auto perform_draw = [&]() {
    if (strip_dummy_rtv) {
      ctx->OMSetRenderTargets(0u, nullptr, dsv);
    }
    issue_draw(ctx);
    if (strip_dummy_rtv) {
      ctx->OMSetRenderTargets(1u, rtvs, dsv);
    }
  };

  bool cb1_known = false;
  uint64_t cb1_hash = 0u;
  uint64_t srv_gen = 0u;
  {
    const std::shared_lock lock(g_resources.mutex);
    if (const auto it = g_resources.hashes.find(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cb1)));
        it != g_resources.hashes.end()) {
      cb1_hash = it->second;
      cb1_known = true;
    }
    if (const auto it = g_resources.write_generations.find(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(srv_res)));
        it != g_resources.write_generations.end()) {
      srv_gen = it->second;
    }
  }
  if (!cb1_known) {
    perform_draw();
    cleanup();
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.uncached += 1u;
    return true;
  }

  bool hit = false;
  bool create_failed = false;
  bool need_create = false;
  bool stable_snapshot = false;
  {
    const std::unique_lock lock(g_cache.mutex);
    auto& entry = g_cache.entries[ShadowCacheKey{.dsv_res = dsv_res, .dsv_subresource = dsv_subresource}];
    if (entry.create_failed) {
      create_failed = true;
    } else {
      const bool same_key = entry.width == dsv_tex_desc.Width && entry.height == dsv_tex_desc.Height
          && entry.format == dsv_tex_desc.Format && entry.srv_res == srv_res
          && entry.srv_write_gen == srv_gen && entry.cb1_hash == cb1_hash;
      if (entry.populated && entry.cache_tex != nullptr && same_key) {
        entry.cache_tex->AddRef();
        snapshot_tex = entry.cache_tex;
        hit = true;
      } else if (!entry.populated && same_key) {
        stable_snapshot = true;
        if (entry.cache_tex != nullptr) {
          entry.cache_tex->AddRef();
          snapshot_tex = entry.cache_tex;
        } else {
          need_create = true;
        }
      }
    }
  }
  if (hit) {
    ctx->CopySubresourceRegion(dsv_res, dsv_subresource, 0u, 0u, 0u, snapshot_tex, 0u, nullptr);
    cleanup();
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.hits += 1u;
    return true;
  }
  if (create_failed) {
    perform_draw();
    cleanup();
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.uncached += 1u;
    return true;
  }

  if (!stable_snapshot) {
    perform_draw();
    {
      const std::unique_lock lock(g_cache.mutex);
      auto& entry = g_cache.entries[ShadowCacheKey{.dsv_res = dsv_res, .dsv_subresource = dsv_subresource}];
      entry.width = dsv_tex_desc.Width;
      entry.height = dsv_tex_desc.Height;
      entry.format = dsv_tex_desc.Format;
      entry.srv_res = srv_res;
      entry.srv_write_gen = srv_gen;
      entry.cb1_hash = cb1_hash;
      entry.populated = false;
    }
    cleanup();
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.misses += 1u;
    return true;
  }

  if (need_create) {
    D3D11_TEXTURE2D_DESC cache_desc = {};
    cache_desc.Width = dsv_tex_desc.Width;
    cache_desc.Height = dsv_tex_desc.Height;
    cache_desc.MipLevels = 1u;
    cache_desc.ArraySize = 1u;
    cache_desc.Format = dsv_tex_desc.Format;
    cache_desc.SampleDesc.Count = 1u;
    cache_desc.SampleDesc.Quality = 0u;
    cache_desc.Usage = D3D11_USAGE_DEFAULT;
    cache_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    cache_desc.CPUAccessFlags = 0u;
    cache_desc.MiscFlags = 0u;
    auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
    bool created = false;
    if (native_device != nullptr) {
      ID3D11Texture2D* created_tex = nullptr;
      if (SUCCEEDED(native_device->CreateTexture2D(&cache_desc, nullptr, &created_tex)) && created_tex != nullptr) {
        snapshot_tex = created_tex;
        created = true;
      } else if (created_tex != nullptr) {
        created_tex->Release();
      }
    }
    if (!created) {
      {
        const std::unique_lock lock(g_cache.mutex);
        g_cache.entries[ShadowCacheKey{.dsv_res = dsv_res, .dsv_subresource = dsv_subresource}].create_failed = true;
      }
      perform_draw();
      cleanup();
      const std::unique_lock lock(g_counters.mutex);
      g_counters.frame.uncached += 1u;
      return true;
    }
  }

  perform_draw();
  ctx->CopySubresourceRegion(snapshot_tex, 0u, 0u, 0u, 0u, dsv_res, dsv_subresource, nullptr);

  ID3D11Texture2D* retired_tex = nullptr;
  {
    const std::unique_lock lock(g_cache.mutex);
    auto& entry = g_cache.entries[ShadowCacheKey{.dsv_res = dsv_res, .dsv_subresource = dsv_subresource}];
    if (need_create) {
      if (entry.cache_tex != nullptr && entry.cache_tex != snapshot_tex) {
        retired_tex = entry.cache_tex;
      }
      entry.cache_tex = snapshot_tex;
      entry.create_failed = false;
    }
    entry.width = dsv_tex_desc.Width;
    entry.height = dsv_tex_desc.Height;
    entry.format = dsv_tex_desc.Format;
    entry.srv_res = srv_res;
    entry.srv_write_gen = srv_gen;
    entry.cb1_hash = cb1_hash;
    entry.populated = true;
  }
  if (need_create) snapshot_tex = nullptr;
  if (retired_tex != nullptr) retired_tex->Release();
  cleanup();
  const std::unique_lock lock(g_counters.mutex);
  g_counters.frame.misses += 1u;
  return true;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  return ApplyShadowStitchDraw(cmd_list, [=](ID3D11DeviceContext* ctx) {
    if (instance_count == 1u && first_instance == 0u) {
      ctx->Draw(vertex_count, first_vertex);
    } else {
      ctx->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance);
    }
  });
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  return ApplyShadowStitchDraw(cmd_list, [=](ID3D11DeviceContext* ctx) {
    ctx->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
  });
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  SyncEnabled();
  ShadowCacheCounters last_frame;
  ShadowCacheCounters total;
  {
    const std::unique_lock lock(g_counters.mutex);
    auto& stats = g_counters;
    stats.last_frame = stats.frame;
    stats.total.hits += stats.frame.hits;
    stats.total.misses += stats.frame.misses;
    stats.total.uncached += stats.frame.uncached;
    stats.frame = ShadowCacheCounters{};
    last_frame = stats.last_frame;
    total = stats.total;
  }
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  uint64_t classified_ps = 0u;
  {
    const std::shared_lock lock(g_pipelines.mutex);
    classified_ps = static_cast<uint64_t>(g_pipelines.stitch_hashes.size());
  }
  const std::string section = std::format(
      "[shadow_cache]\n"
      "shadow_cache: {} | classified_ps={} | last_frame: hits={} misses={} uncached={} | total: hits={} misses={}",
      (g_enabled.load(std::memory_order_relaxed) ? "on" : "off"), classified_ps, last_frame.hits,
      last_frame.misses, last_frame.uncached, total.hits, total.misses);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.shadow_cache_section = section;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  std::vector<ID3D11Texture2D*> textures;
  {
    const std::unique_lock lock(g_cache.mutex);
    for (const auto& [key, entry] : g_cache.entries) {
      (void)key;
      if (entry.cache_tex != nullptr) {
        textures.push_back(entry.cache_tex);
      }
    }
    g_cache.entries.clear();
  }
  {
    const std::unique_lock lock(g_resources.mutex);
    g_resources.hashes.clear();
    g_resources.pending_maps.clear();
    g_resources.write_generations.clear();
    g_pending_map_count.store(0u, std::memory_order_relaxed);
  }
  {
    const std::unique_lock lock(g_pipelines.mutex);
    g_pipelines.classified.clear();
    g_pipelines.active.clear();
    g_pipelines.stitch_hashes.clear();
  }
  for (auto* texture : textures) {
    if (texture != nullptr) {
      texture->Release();
    }
  }
}

}  // namespace falcom_opt::shadow_cache
