#pragma once

// WRV Upgrade 1: persistent D3D11 static mesh cache for probe and voxel replay.

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcom_wrv::static_cache {

struct StaticCacheStats {
  uint32_t entries = 0u;
  uint32_t max_entries = 0u;
  uint64_t hits = 0u;
  uint64_t captures = 0u;
  uint64_t replayed_probe = 0u;
  uint64_t replayed_voxel = 0u;
  uint64_t vram_bytes = 0u;
};

struct StaticMeshEntry {
  uint64_t key = 0u;
  bool indexed = false;
  uint32_t count = 0u;
  uint32_t instance_count = 0u;
  uint32_t first = 0u;
  int32_t vertex_offset = 0;
  uint32_t first_instance = 0u;
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ID3D11VertexShader* vs = nullptr;
  ID3D11InputLayout* input_layout = nullptr;
  std::array<ID3D11Buffer*, 8> vbs = {};
  std::array<UINT, 8> vb_strides = {};
  std::array<UINT, 8> vb_offsets = {};
  ID3D11Buffer* ib = nullptr;
  DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
  UINT ib_offset = 0u;
  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> vs_cbs = {};
  std::array<ID3D11ShaderResourceView*, 16> vs_srvs = {};
  ID3D11ShaderResourceView* ps_albedo_srv = nullptr;
  bool from_shadow = false;
  int32_t scene_cb_slot = -1;
  int32_t shadow_cb_slot = -1;
  uint64_t last_seen_frame = 0u;
  uint64_t last_probe_gen = 0u;
  uint64_t last_voxel_epoch = 0u;
  uint64_t snapshot_bytes = 0u;
  std::vector<uint64_t> tracked_handles;
};

inline void ReleaseEntry(StaticMeshEntry* entry) {
  if (entry == nullptr) return;
  const auto release = [](auto*& object) {
    if (object != nullptr) {
      object->Release();
      object = nullptr;
    }
  };
  release(entry->vs);
  release(entry->input_layout);
  for (auto*& buffer : entry->vbs) release(buffer);
  release(entry->ib);
  for (auto*& buffer : entry->vs_cbs) release(buffer);
  for (auto*& view : entry->vs_srvs) release(view);
  release(entry->ps_albedo_srv);
  *entry = {};
}

namespace internal {

struct EntryDeleter {
  void operator()(StaticMeshEntry* entry) const {
    ReleaseEntry(entry);
    delete entry;
  }
};

}  // namespace internal

struct StaticCacheState {
  std::shared_mutex mutex;
  std::unordered_map<uint64_t, std::shared_ptr<StaticMeshEntry>> entries;
  StaticCacheStats stats;
};

inline StaticCacheState g_static_cache;

inline bool CaptureDraw(ID3D11Device* device, ID3D11DeviceContext* ctx, uint64_t frame, uint64_t key, bool indexed,
                        uint32_t count, uint32_t instance_count, uint32_t first, int32_t vertex_offset,
                        uint32_t first_instance, bool from_shadow, int32_t scene_cb_slot, int32_t shadow_cb_slot,
                        uint32_t max_entries) {
  if (device == nullptr || ctx == nullptr) return false;
  const uint32_t clamped_max_entries = std::clamp(max_entries, 64u, 2048u);
  {
    const std::unique_lock lock(g_static_cache.mutex);
    if (const auto found = g_static_cache.entries.find(key); found != g_static_cache.entries.end()) {
      const auto& [entry_key, cached] = *found;
      (void)entry_key;
      cached->last_seen_frame = frame;
      ++g_static_cache.stats.hits;
      g_static_cache.stats.max_entries = clamped_max_entries;
      return false;
    }
  }

  std::shared_ptr<StaticMeshEntry> entry(new StaticMeshEntry{}, internal::EntryDeleter{});
  entry->key = key;
  entry->indexed = indexed;
  entry->count = count;
  entry->instance_count = instance_count;
  entry->first = first;
  entry->vertex_offset = vertex_offset;
  entry->first_instance = first_instance;
  entry->from_shadow = from_shadow;
  entry->scene_cb_slot = scene_cb_slot;
  entry->shadow_cb_slot = shadow_cb_slot;
  entry->last_seen_frame = frame;

  const auto track_resource = [&entry](uint64_t handle) {
    if (handle == 0u) return;
    if (std::find(entry->tracked_handles.begin(), entry->tracked_handles.end(), handle)
        != entry->tracked_handles.end()) {
      return;
    }
    entry->tracked_handles.push_back(handle);
  };
  const auto track_view = [&track_resource](ID3D11ShaderResourceView* view) {
    track_resource(reinterpret_cast<uint64_t>(view));
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    if (resource != nullptr) {
      track_resource(reinterpret_cast<uint64_t>(resource));
      resource->Release();
    }
  };

  ctx->IAGetPrimitiveTopology(&entry->topology);
  ctx->IAGetInputLayout(&entry->input_layout);
  ctx->VSGetShader(&entry->vs, nullptr, nullptr);
  ctx->IAGetVertexBuffers(0u, static_cast<UINT>(entry->vbs.size()), entry->vbs.data(), entry->vb_strides.data(),
                          entry->vb_offsets.data());
  ctx->IAGetIndexBuffer(&entry->ib, &entry->ib_format, &entry->ib_offset);
  for (auto* buffer : entry->vbs) track_resource(reinterpret_cast<uint64_t>(buffer));
  track_resource(reinterpret_cast<uint64_t>(entry->ib));

  std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT> bound_cbs = {};
  ctx->VSGetConstantBuffers(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, bound_cbs.data());
  bool snapshot_ok = true;
  uint64_t snapshot_bytes = 0u;
  for (uint32_t slot = 0u; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
    ID3D11Buffer* const source = bound_cbs[slot];
    if (source == nullptr) continue;
    D3D11_BUFFER_DESC desc = {};
    source->GetDesc(&desc);
    track_resource(reinterpret_cast<uint64_t>(source));
    if (desc.Usage == D3D11_USAGE_IMMUTABLE) {
      entry->vs_cbs[slot] = source;
      bound_cbs[slot] = nullptr;
      continue;
    }
    // Falcom updates per-draw D3D11_USAGE_DEFAULT and DYNAMIC VS CBs before flush; own a stable copy.
    D3D11_BUFFER_DESC copy_desc = desc;
    copy_desc.Usage = D3D11_USAGE_DEFAULT;
    copy_desc.CPUAccessFlags = 0u;
    copy_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    copy_desc.MiscFlags = 0u;
    ID3D11Buffer* copy = nullptr;
    if (FAILED(device->CreateBuffer(&copy_desc, nullptr, &copy))) {
      snapshot_ok = false;
      break;
    }
    ctx->CopyResource(copy, source);
    entry->vs_cbs[slot] = copy;
    snapshot_bytes += static_cast<uint64_t>(copy_desc.ByteWidth);
  }
  for (auto*& buffer : bound_cbs) {
    if (buffer != nullptr) {
      buffer->Release();
      buffer = nullptr;
    }
  }
  if (!snapshot_ok) {
    entry.reset();
    return false;
  }
  entry->snapshot_bytes = snapshot_bytes;

  ctx->VSGetShaderResources(0u, static_cast<UINT>(entry->vs_srvs.size()), entry->vs_srvs.data());
  for (auto* view : entry->vs_srvs) {
    if (view != nullptr) track_view(view);
  }

  ID3D11ShaderResourceView* ps_t0 = nullptr;
  ctx->PSGetShaderResources(0u, 1u, &ps_t0);
  if (ps_t0 != nullptr) {
    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
    ps_t0->GetDesc(&view_desc);
    if (view_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) {
      entry->ps_albedo_srv = ps_t0;
      track_view(ps_t0);
    } else {
      ps_t0->Release();
    }
  }

  std::vector<std::shared_ptr<StaticMeshEntry>> evicted;
  bool duplicate = false;
  {
    const std::unique_lock lock(g_static_cache.mutex);
    if (const auto found = g_static_cache.entries.find(key); found != g_static_cache.entries.end()) {
      const auto& [entry_key, cached] = *found;
      (void)entry_key;
      cached->last_seen_frame = frame;
      ++g_static_cache.stats.hits;
      duplicate = true;
    } else {
      while (!g_static_cache.entries.empty() && g_static_cache.entries.size() >= clamped_max_entries) {
        uint64_t oldest_key = 0u;
        uint64_t oldest_frame = 0u;
        bool has_oldest = false;
        for (const auto& [entry_key, cached] : g_static_cache.entries) {
          if (!has_oldest || cached->last_seen_frame < oldest_frame
              || (cached->last_seen_frame == oldest_frame && entry_key < oldest_key)) {
            oldest_key = entry_key;
            oldest_frame = cached->last_seen_frame;
            has_oldest = true;
          }
        }
        auto node = g_static_cache.entries.extract(oldest_key);
        if (node.empty()) break;
        g_static_cache.stats.vram_bytes -= node.mapped()->snapshot_bytes;
        evicted.push_back(std::move(node.mapped()));
      }
      const uint64_t entry_bytes = entry->snapshot_bytes;
      g_static_cache.entries.emplace(key, std::move(entry));
      g_static_cache.stats.entries = static_cast<uint32_t>(g_static_cache.entries.size());
      g_static_cache.stats.max_entries = clamped_max_entries;
      ++g_static_cache.stats.captures;
      g_static_cache.stats.vram_bytes += entry_bytes;
    }
    if (duplicate) {
      g_static_cache.stats.max_entries = clamped_max_entries;
    }
  }
  if (duplicate) {
    entry.reset();
    return false;
  }
  evicted.clear();
  return true;
}

namespace internal {

template <typename ReplayFn>
inline uint32_t ReplayEntries(ID3D11DeviceContext* ctx, uint64_t generation, bool generation_is_probe,
                              uint32_t max_draws, uint64_t max_tris, ReplayFn&& fn) {
  if (ctx == nullptr || max_draws == 0u || max_tris == 0u) return 0u;
  std::vector<std::shared_ptr<StaticMeshEntry>> replay;
  {
    const std::unique_lock lock(g_static_cache.mutex);
    replay.reserve((std::min)(g_static_cache.entries.size(), static_cast<std::size_t>(max_draws)));
    uint64_t used_tris = 0u;
    for (const auto& [entry_key, entry] : g_static_cache.entries) {
      (void)entry_key;
      if (replay.size() >= max_draws || used_tris >= max_tris) break;
      const uint64_t entry_generation = (generation_is_probe ? entry->last_probe_gen : entry->last_voxel_epoch);
      if (entry_generation == generation) continue;
      uint64_t primitives = 0u;
      if (entry->topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
          || entry->topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ) {
        primitives = entry->count > 2u ? static_cast<uint64_t>(entry->count - 2u) : 0u;
      } else {
        primitives = static_cast<uint64_t>(entry->count / 3u);
      }
      const uint64_t instances = entry->instance_count > 0u ? static_cast<uint64_t>(entry->instance_count) : 1u;
      const uint64_t draw_tris = primitives * instances;
      if (draw_tris > max_tris - used_tris) break;
      used_tris += draw_tris;
      if (generation_is_probe) {
        entry->last_probe_gen = generation;
      } else {
        entry->last_voxel_epoch = generation;
      }
      replay.push_back(entry);
    }
    const uint32_t selected = static_cast<uint32_t>(replay.size());
    if (generation_is_probe) {
      g_static_cache.stats.replayed_probe += selected;
    } else {
      g_static_cache.stats.replayed_voxel += selected;
    }
  }
  for (const auto& entry : replay) {
    ctx->IASetInputLayout(entry->input_layout);
    ctx->IASetPrimitiveTopology(entry->topology);
    ctx->IASetVertexBuffers(0u, static_cast<UINT>(entry->vbs.size()), entry->vbs.data(), entry->vb_strides.data(),
                            entry->vb_offsets.data());
    ctx->IASetIndexBuffer(entry->ib, entry->ib_format, entry->ib_offset);
    ctx->VSSetShader(entry->vs, nullptr, 0u);
    ctx->VSSetConstantBuffers(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, entry->vs_cbs.data());
    ctx->VSSetShaderResources(0u, static_cast<UINT>(entry->vs_srvs.size()), entry->vs_srvs.data());
    ID3D11ShaderResourceView* const albedo_srv = entry->ps_albedo_srv;
    ctx->PSSetShaderResources(0u, 1u, &albedo_srv);
    fn(*entry);
  }
  return static_cast<uint32_t>(replay.size());
}

}  // namespace internal

template <typename ReplayFn>
inline uint32_t ReplayForProbe(ID3D11DeviceContext* ctx, uint64_t probe_gen, uint32_t max_draws, uint64_t max_tris,
                               ReplayFn&& fn) {
  return internal::ReplayEntries(ctx, probe_gen, true, max_draws, max_tris, std::forward<ReplayFn>(fn));
}

template <typename ReplayFn>
inline uint32_t ReplayForVoxel(ID3D11DeviceContext* ctx, uint64_t voxel_epoch, uint32_t max_draws, uint64_t max_tris,
                               ReplayFn&& fn) {
  return internal::ReplayEntries(ctx, voxel_epoch, false, max_draws, max_tris, std::forward<ReplayFn>(fn));
}

inline void OnDestroyResource(uint64_t handle) {
  if (handle == 0u) return;
  std::vector<std::shared_ptr<StaticMeshEntry>> evicted;
  {
    const std::unique_lock lock(g_static_cache.mutex);
    std::vector<uint64_t> destroyed_keys;
    for (const auto& [entry_key, cached] : g_static_cache.entries) {
      if (std::find(cached->tracked_handles.begin(), cached->tracked_handles.end(), handle)
          != cached->tracked_handles.end()) {
        destroyed_keys.push_back(entry_key);
      }
    }
    for (uint64_t destroyed_key : destroyed_keys) {
      auto node = g_static_cache.entries.extract(destroyed_key);
      if (node.empty()) continue;
      g_static_cache.stats.vram_bytes -= node.mapped()->snapshot_bytes;
      evicted.push_back(std::move(node.mapped()));
    }
    g_static_cache.stats.entries = static_cast<uint32_t>(g_static_cache.entries.size());
  }
  evicted.clear();
}

inline void Clear() {
  std::unordered_map<uint64_t, std::shared_ptr<StaticMeshEntry>> discarded;
  {
    const std::unique_lock lock(g_static_cache.mutex);
    discarded.swap(g_static_cache.entries);
    g_static_cache.stats = {};
  }
  discarded.clear();
}

inline StaticCacheStats GetStats() {
  const std::shared_lock lock(g_static_cache.mutex);
  return g_static_cache.stats;
}

}  // namespace falcom_wrv::static_cache
