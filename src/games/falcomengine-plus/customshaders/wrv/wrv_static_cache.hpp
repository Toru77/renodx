#pragma once

// WRV Upgrade 1: persistent D3D11 static mesh cache for probe and voxel replay.

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcom_wrv::static_cache {

inline constexpr uint32_t kMaxStaticCacheSlots = 2048u;
inline constexpr uint32_t kInstanceStrideBytes = 160u;
inline constexpr uint64_t kInstanceBufferBytes =
    static_cast<uint64_t>(kMaxStaticCacheSlots) * static_cast<uint64_t>(kInstanceStrideBytes);
inline constexpr uint32_t kInvalidInstanceSlot = (std::numeric_limits<uint32_t>::max)();

inline bool IsColourOverlayFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32_FLOAT:
    case DXGI_FORMAT_B5G6R5_UNORM:
    case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM:
      return true;
    default:
      return false;
  }
}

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
  ID3D11ShaderResourceView* ps_albedo1_srv = nullptr;
  bool from_shadow = false;
  int32_t scene_cb_slot = -1;
  int32_t shadow_cb_slot = -1;
  int32_t uv_slot = -1;
  uint64_t last_seen_frame = 0u;
  uint64_t last_probe_gen = 0u;
  uint64_t last_voxel_epoch = 0u;
  uint64_t snapshot_bytes = 0u;
  uint32_t instance_slot = kInvalidInstanceSlot;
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
  release(entry->ps_albedo1_srv);
  *entry = {};
}

struct StaticCacheState {
  std::shared_mutex mutex;
  std::unordered_map<uint64_t, std::shared_ptr<StaticMeshEntry>> entries;
  StaticCacheStats stats;
  ID3D11Buffer* instances_buf = nullptr;
  ID3D11ShaderResourceView* instances_srv = nullptr;
  ID3D11UnorderedAccessView* instances_uav = nullptr;
  ID3D11Buffer* cb1_scratch_buf = nullptr;
  ID3D11UnorderedAccessView* cb1_scratch_uav = nullptr;
  ID3D11Buffer* copy_params_cb = nullptr;
  std::vector<uint32_t> free_slots;
  uint32_t next_slot = 0u;
  bool instance_pool_counted = false;
};

inline StaticCacheState g_static_cache;

namespace internal {

inline void ReturnInstanceSlot(uint32_t slot) {
  if (slot == kInvalidInstanceSlot) return;
  const std::unique_lock lock(g_static_cache.mutex);
  if (slot < g_static_cache.next_slot) {
    g_static_cache.free_slots.push_back(slot);
  }
}

struct EntryDeleter {
  void operator()(StaticMeshEntry* entry) const {
    const uint32_t slot = entry->instance_slot;
    ReleaseEntry(entry);
    delete entry;
    ReturnInstanceSlot(slot);
  }
};

}  // namespace internal

inline bool CaptureDraw(ID3D11Device* device, ID3D11DeviceContext* ctx, uint64_t frame, uint64_t key, bool indexed,
                        uint32_t count, uint32_t instance_count, uint32_t first, int32_t vertex_offset,
                        uint32_t first_instance, bool from_shadow, int32_t scene_cb_slot, int32_t shadow_cb_slot,
                        uint32_t max_entries, ID3D11ComputeShader* copy_cs = nullptr, int32_t uv_slot = -1,
                        bool has_tex1 = false) {
  if (device == nullptr || ctx == nullptr || instance_count > 1u) return false;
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
  entry->uv_slot = uv_slot;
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
  bool needs_instance_snapshot = false;
  uint32_t src_max_elements = 0u;
  if (ID3D11ShaderResourceView* const srv15 = entry->vs_srvs[15]; srv15 != nullptr) {
    ID3D11Resource* resource = nullptr;
    srv15->GetResource(&resource);
    if (resource != nullptr) {
      ID3D11Buffer* buf = nullptr;
      if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Buffer), reinterpret_cast<void**>(&buf)))
          && buf != nullptr) {
        D3D11_BUFFER_DESC buf_desc = {};
        buf->GetDesc(&buf_desc);
        if ((buf_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) != 0u
            && buf_desc.StructureByteStride == kInstanceStrideBytes && buf_desc.Usage == D3D11_USAGE_DYNAMIC) {
          needs_instance_snapshot = true;
          src_max_elements = buf_desc.ByteWidth / kInstanceStrideBytes;
        }
        buf->Release();
      }
      resource->Release();
    }
  }

  if (needs_instance_snapshot && instance_count > 1u) {
    entry.reset();
    return false;
  }

  for (size_t slot = 0u; slot < entry->vs_srvs.size(); ++slot) {
    if (slot == 15u && needs_instance_snapshot) continue;
    if (entry->vs_srvs[slot] != nullptr) track_view(entry->vs_srvs[slot]);
  }

  if (needs_instance_snapshot) {
    if (copy_cs == nullptr || entry->vs_cbs[1] == nullptr) {
      entry.reset();
      return false;
    }
    D3D11_BUFFER_DESC cb1_desc = {};
    entry->vs_cbs[1]->GetDesc(&cb1_desc);
    if (cb1_desc.Usage != D3D11_USAGE_DEFAULT || cb1_desc.ByteWidth < 16u) {
      entry.reset();
      return false;
    }

    bool pool_ready = false;
    {
      const std::shared_lock lock(g_static_cache.mutex);
      pool_ready = (g_static_cache.instances_buf != nullptr && g_static_cache.instances_srv != nullptr
                    && g_static_cache.instances_uav != nullptr && g_static_cache.cb1_scratch_buf != nullptr
                    && g_static_cache.cb1_scratch_uav != nullptr && g_static_cache.copy_params_cb != nullptr);
    }

    if (!pool_ready) {
      ID3D11Buffer* new_instances_buf = nullptr;
      ID3D11ShaderResourceView* new_instances_srv = nullptr;
      ID3D11UnorderedAccessView* new_instances_uav = nullptr;
      ID3D11Buffer* new_cb1_scratch_buf = nullptr;
      ID3D11UnorderedAccessView* new_cb1_scratch_uav = nullptr;
      ID3D11Buffer* new_copy_params_cb = nullptr;

      const D3D11_BUFFER_DESC inst_desc = {
          .ByteWidth = kMaxStaticCacheSlots * kInstanceStrideBytes,
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
          .CPUAccessFlags = 0u,
          .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED,
          .StructureByteStride = kInstanceStrideBytes,
      };
      const D3D11_SHADER_RESOURCE_VIEW_DESC inst_srv_desc = {
          .Format = DXGI_FORMAT_UNKNOWN,
          .ViewDimension = D3D11_SRV_DIMENSION_BUFFER,
          .Buffer = {.FirstElement = 0u, .NumElements = kMaxStaticCacheSlots},
      };
      const D3D11_UNORDERED_ACCESS_VIEW_DESC inst_uav_desc = {
          .Format = DXGI_FORMAT_UNKNOWN,
          .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
          .Buffer = {.FirstElement = 0u, .NumElements = kMaxStaticCacheSlots, .Flags = 0u},
      };
      const D3D11_BUFFER_DESC scratch_desc = {
          .ByteWidth = 16u,
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
          .CPUAccessFlags = 0u,
          .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
          .StructureByteStride = 0u,
      };
      const D3D11_UNORDERED_ACCESS_VIEW_DESC scratch_uav_desc = {
          .Format = DXGI_FORMAT_R32_TYPELESS,
          .ViewDimension = D3D11_UAV_DIMENSION_BUFFER,
          .Buffer = {.FirstElement = 0u, .NumElements = 4u, .Flags = D3D11_BUFFER_UAV_FLAG_RAW},
      };
      const D3D11_BUFFER_DESC params_desc = {
          .ByteWidth = 16u,
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
          .CPUAccessFlags = 0u,
          .MiscFlags = 0u,
          .StructureByteStride = 0u,
      };

      const bool created = SUCCEEDED(device->CreateBuffer(&inst_desc, nullptr, &new_instances_buf))
                           && SUCCEEDED(device->CreateShaderResourceView(new_instances_buf, &inst_srv_desc,
                                                                         &new_instances_srv))
                           && SUCCEEDED(device->CreateUnorderedAccessView(new_instances_buf, &inst_uav_desc,
                                                                          &new_instances_uav))
                           && SUCCEEDED(device->CreateBuffer(&scratch_desc, nullptr, &new_cb1_scratch_buf))
                           && SUCCEEDED(device->CreateUnorderedAccessView(new_cb1_scratch_buf, &scratch_uav_desc,
                                                                          &new_cb1_scratch_uav))
                           && SUCCEEDED(device->CreateBuffer(&params_desc, nullptr, &new_copy_params_cb));

      const auto release_com = [](auto*& object) {
        if (object != nullptr) {
          object->Release();
          object = nullptr;
        }
      };

      if (!created) {
        release_com(new_copy_params_cb);
        release_com(new_cb1_scratch_uav);
        release_com(new_cb1_scratch_buf);
        release_com(new_instances_uav);
        release_com(new_instances_srv);
        release_com(new_instances_buf);
        entry.reset();
        return false;
      }

      {
        const std::unique_lock lock(g_static_cache.mutex);
        if (g_static_cache.instances_buf == nullptr) {
          g_static_cache.instances_buf = new_instances_buf;
          g_static_cache.instances_srv = new_instances_srv;
          g_static_cache.instances_uav = new_instances_uav;
          g_static_cache.cb1_scratch_buf = new_cb1_scratch_buf;
          g_static_cache.cb1_scratch_uav = new_cb1_scratch_uav;
          g_static_cache.copy_params_cb = new_copy_params_cb;
          new_instances_buf = nullptr;
          new_instances_srv = nullptr;
          new_instances_uav = nullptr;
          new_cb1_scratch_buf = nullptr;
          new_cb1_scratch_uav = nullptr;
          new_copy_params_cb = nullptr;
          if (!g_static_cache.instance_pool_counted) {
            g_static_cache.stats.vram_bytes += kInstanceBufferBytes;
            g_static_cache.instance_pool_counted = true;
          }
        }
      }
      release_com(new_copy_params_cb);
      release_com(new_cb1_scratch_uav);
      release_com(new_cb1_scratch_buf);
      release_com(new_instances_uav);
      release_com(new_instances_srv);
      release_com(new_instances_buf);
    }

    uint32_t dst_slot = kInvalidInstanceSlot;
    ID3D11ShaderResourceView* pool_srv = nullptr;
    ID3D11UnorderedAccessView* pool_uav = nullptr;
    ID3D11Buffer* scratch_buf = nullptr;
    ID3D11UnorderedAccessView* scratch_uav = nullptr;
    ID3D11Buffer* params_cb = nullptr;
    {
      const std::unique_lock lock(g_static_cache.mutex);
      if (g_static_cache.instances_srv != nullptr && g_static_cache.instances_uav != nullptr
          && g_static_cache.cb1_scratch_buf != nullptr && g_static_cache.cb1_scratch_uav != nullptr
          && g_static_cache.copy_params_cb != nullptr) {
        if (!g_static_cache.free_slots.empty()) {
          dst_slot = g_static_cache.free_slots.back();
          g_static_cache.free_slots.pop_back();
        } else if (g_static_cache.next_slot < kMaxStaticCacheSlots) {
          dst_slot = g_static_cache.next_slot++;
        }
        if (dst_slot != kInvalidInstanceSlot) {
          pool_srv = g_static_cache.instances_srv;
          pool_srv->AddRef();
          pool_uav = g_static_cache.instances_uav;
          pool_uav->AddRef();
          scratch_buf = g_static_cache.cb1_scratch_buf;
          scratch_buf->AddRef();
          scratch_uav = g_static_cache.cb1_scratch_uav;
          scratch_uav->AddRef();
          params_cb = g_static_cache.copy_params_cb;
          params_cb->AddRef();
        }
      }
    }

    if (dst_slot == kInvalidInstanceSlot) {
      entry.reset();
      return false;
    }
    entry->instance_slot = dst_slot;

    // Save minimal CS state mutated by the 1-thread snapshot dispatch.
    ID3D11ComputeShader* prev_cs = nullptr;
    ctx->CSGetShader(&prev_cs, nullptr, nullptr);
    ID3D11ShaderResourceView* prev_t0 = nullptr;
    ctx->CSGetShaderResources(0u, 1u, &prev_t0);
    ID3D11UnorderedAccessView* prev_uavs[2] = {};
    ctx->CSGetUnorderedAccessViews(0u, 2u, prev_uavs);
    ID3D11Buffer* prev_cbs[2] = {};
    ctx->CSGetConstantBuffers(0u, 2u, prev_cbs);

    const uint32_t copy_params[4] = {dst_slot, src_max_elements, 0u, 0u};
    ctx->UpdateSubresource(params_cb, 0u, nullptr, copy_params, 0u, 0u);

    ctx->CSSetShader(copy_cs, nullptr, 0u);
    ID3D11Buffer* bind_cbs[2] = {params_cb, entry->vs_cbs[1]};
    ctx->CSSetConstantBuffers(0u, 2u, bind_cbs);
    ID3D11ShaderResourceView* bind_t0 = entry->vs_srvs[15];
    ctx->CSSetShaderResources(0u, 1u, &bind_t0);
    ID3D11UnorderedAccessView* bind_uavs[2] = {pool_uav, scratch_uav};
    ctx->CSSetUnorderedAccessViews(0u, 2u, bind_uavs, nullptr);
    ctx->Dispatch(1u, 1u, 1u);

    ID3D11UnorderedAccessView* null_uavs[2] = {};
    ctx->CSSetUnorderedAccessViews(0u, 2u, null_uavs, nullptr);
    ID3D11ShaderResourceView* null_t0 = nullptr;
    ctx->CSSetShaderResources(0u, 1u, &null_t0);

    ctx->CSSetShader(prev_cs, nullptr, 0u);
    ctx->CSSetShaderResources(0u, 1u, &prev_t0);
    ctx->CSSetUnorderedAccessViews(0u, 2u, prev_uavs, nullptr);
    ctx->CSSetConstantBuffers(0u, 2u, prev_cbs);

    const auto release_com = [](auto*& object) {
      if (object != nullptr) {
        object->Release();
        object = nullptr;
      }
    };
    release_com(prev_cs);
    release_com(prev_t0);
    for (auto*& uav : prev_uavs) release_com(uav);
    for (auto*& cb : prev_cbs) release_com(cb);

    const D3D11_BOX cb1_box = {0u, 0u, 0u, 16u, 1u, 1u};
    ctx->CopySubresourceRegion(entry->vs_cbs[1], 0u, 0u, 0u, 0u, scratch_buf, 0u, &cb1_box);

    // Replace Falcom's dynamic instances_g SRV with our owned snapshot pool SRV.
    entry->vs_srvs[15]->Release();
    entry->vs_srvs[15] = pool_srv;
    pool_srv = nullptr;

    release_com(pool_uav);
    release_com(scratch_buf);
    release_com(scratch_uav);
    release_com(params_cb);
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
  if (has_tex1) {
    ID3D11ShaderResourceView* ps_t1 = nullptr;
    ctx->PSGetShaderResources(1u, 1u, &ps_t1);
    if (ps_t1 != nullptr) {
      D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
      ps_t1->GetDesc(&view_desc);
      if (view_desc.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D
          && IsColourOverlayFormat(view_desc.Format)) {
        entry->ps_albedo1_srv = ps_t1;
        track_view(ps_t1);
      } else {
        ps_t1->Release();
      }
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
    ID3D11ShaderResourceView* const albedo_srvs[2] = {entry->ps_albedo_srv, entry->ps_albedo1_srv};
    ctx->PSSetShaderResources(0u, 2u, albedo_srvs);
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
  ID3D11Buffer* old_instances_buf = nullptr;
  ID3D11ShaderResourceView* old_instances_srv = nullptr;
  ID3D11UnorderedAccessView* old_instances_uav = nullptr;
  ID3D11Buffer* old_cb1_scratch_buf = nullptr;
  ID3D11UnorderedAccessView* old_cb1_scratch_uav = nullptr;
  ID3D11Buffer* old_copy_params_cb = nullptr;
  {
    const std::unique_lock lock(g_static_cache.mutex);
    discarded.swap(g_static_cache.entries);
    old_instances_buf = g_static_cache.instances_buf;
    old_instances_srv = g_static_cache.instances_srv;
    old_instances_uav = g_static_cache.instances_uav;
    old_cb1_scratch_buf = g_static_cache.cb1_scratch_buf;
    old_cb1_scratch_uav = g_static_cache.cb1_scratch_uav;
    old_copy_params_cb = g_static_cache.copy_params_cb;
    g_static_cache.instances_buf = nullptr;
    g_static_cache.instances_srv = nullptr;
    g_static_cache.instances_uav = nullptr;
    g_static_cache.cb1_scratch_buf = nullptr;
    g_static_cache.cb1_scratch_uav = nullptr;
    g_static_cache.copy_params_cb = nullptr;
    g_static_cache.free_slots.clear();
    g_static_cache.next_slot = 0u;
    g_static_cache.instance_pool_counted = false;
    g_static_cache.stats = {};
  }
  discarded.clear();
  const auto release_com = [](auto*& object) {
    if (object != nullptr) {
      object->Release();
      object = nullptr;
    }
  };
  release_com(old_copy_params_cb);
  release_com(old_cb1_scratch_uav);
  release_com(old_cb1_scratch_buf);
  release_com(old_instances_uav);
  release_com(old_instances_srv);
  release_com(old_instances_buf);
}

inline StaticCacheStats GetStats() {
  const std::shared_lock lock(g_static_cache.mutex);
  return g_static_cache.stats;
}

}  // namespace falcom_wrv::static_cache
