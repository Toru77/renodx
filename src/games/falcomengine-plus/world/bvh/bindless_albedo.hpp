#pragma once

// A55 M1: bindless albedo mirrors. Each t0 texture captured for the material atlas also gets an owned D3D11 copy of its
// mip chain from the first mip at or below the Bindless Mip Cap (a BCn top mip stays 4 x 4 aligned), created
// SHARED_NTHANDLE so the D3D12 path tracer opens it into one SRV slot of its bindless heap region. The registry is the
// slot bookkeeping shared by the capture (D3D11, draw threads) and rt12 (D3D12, render thread): a retired slot that
// rt12 opened is scrubbed to a null SRV by rt12 and reused only once its fence completed. Sampling is unchanged (M2).

#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

namespace falcom_world {

inline constexpr uint32_t kBindlessAlbedoHeapBase = 480u;     // after the PT main and water blocks (rt12_backend.hpp static_assert)
inline constexpr uint32_t kBindlessAlbedoCapacity = 2048u;    // SRV slots of the bindless region
inline constexpr uint32_t kBindlessAlbedoSamplers = 16u;      // u x v address modes: wrap, mirror, clamp, mirror once
inline constexpr std::array<uint32_t, 4> kBindlessMipCaps = {256u, 512u, 1024u, 0u};  // PtBindlessMipCap index, 0 = full

enum class BindlessSlotState : uint8_t { FREE,
                                         LIVE,
                                         RETIRED,       // its mirror is gone; rt12 has yet to write the null SRV
                                         QUARANTINED };  // null SRV written; reused once slot_fence has completed

struct BindlessAlbedoMirror {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture11;
  HANDLE shared_handle = nullptr;  // closed right after the D3D12 open (or at retirement)
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t mips = 0u;
  uint64_t bytes = 0u;
  uint32_t slot = 0u;    // index in the bindless region (heap index kBindlessAlbedoHeapBase + slot)
  bool opened = false;   // rt12 holds it in its slot
};

struct BindlessAlbedoStats {
  uint64_t created = 0u;
  uint64_t retired = 0u;
  uint64_t copies = 0u;              // CopySubresourceRegion calls (one per mirrored mip)
  uint64_t rejected_format = 0u;     // view format outside the whitelist (depth, planar, video, other)
  uint64_t immutable_sources = 0u;   // IMMUTABLE game textures mirrored (never shared themselves)
  uint64_t create_failures = 0u;
  uint64_t handle_failures = 0u;     // CreateSharedHandle failed
  uint64_t open_failures = 0u;       // D3D12 OpenSharedHandle failed (rt12)
  uint64_t capacity_refused = 0u;    // no free slot
  uint64_t vram_bytes = 0u;          // bytes of the live mirrors
};

struct BindlessAlbedoRegistry {
  std::shared_mutex mutex;
  std::unordered_map<uint64_t, BindlessAlbedoMirror> mirror_of_texture;  // game texture handle -> mirror
  std::array<BindlessSlotState, kBindlessAlbedoCapacity> slot_state = {};
  std::array<uint64_t, kBindlessAlbedoCapacity> slot_fence = {};  // rt12 fence of a QUARANTINED slot
  std::vector<uint32_t> retired_slots;                            // RETIRED slots in retirement order
  BindlessAlbedoStats stats;
};
inline BindlessAlbedoRegistry g_bindless_albedo;

// bindless_meta: mip count in bits 0..3, top width - 1 in bits 4..17, top height - 1 in bits 18..31.
inline uint32_t PackBindlessAlbedoMeta(uint32_t mips, uint32_t width, uint32_t height) {
  return (std::min)(mips, 15u) | (((std::min)(width, 16384u) - 1u) << 4u) | (((std::min)(height, 16384u) - 1u) << 18u);
}

// Caller holds the registry lock. Drops the mirror; a slot rt12 opened waits for its null SRV and fence, any other is
// free. The D3D11 texture moves to `released`, declared before the lock so it is dropped after it (lock rule).
inline void RetireBindlessAlbedoMirrorLocked(BindlessAlbedoMirror* mirror,
                                             std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>>* released) {
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  released->push_back(std::move(mirror->texture11));
  if (mirror->shared_handle != nullptr) CloseHandle(mirror->shared_handle);
  if (mirror->opened) {
    registry.slot_state[mirror->slot] = BindlessSlotState::RETIRED;
    registry.retired_slots.push_back(mirror->slot);
  } else {
    registry.slot_state[mirror->slot] = BindlessSlotState::FREE;
  }
  registry.stats.vram_bytes -= (std::min)(registry.stats.vram_bytes, mirror->bytes);
  registry.stats.retired += 1u;
}

// True when `texture` had a mirror (A55 M3: its material mappings must then be dropped as a dead texture).
inline bool RetireBindlessAlbedoMirror(uint64_t texture) {
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> released;
  std::unique_lock lock(g_bindless_albedo.mutex);
  const auto it = g_bindless_albedo.mirror_of_texture.find(texture);
  if (it == g_bindless_albedo.mirror_of_texture.end()) return false;
  RetireBindlessAlbedoMirrorLocked(&it->second, &released);
  g_bindless_albedo.mirror_of_texture.erase(it);
  return true;
}

inline bool HasBindlessAlbedoMirror(uint64_t texture) {
  std::shared_lock lock(g_bindless_albedo.mutex);
  return g_bindless_albedo.mirror_of_texture.count(texture) != 0u;
}

// A55 M3: a copy of a texture's mirror for the legacy re-blit (Bindless -> Legacy Atlas). The texture reference keeps
// the D3D11 mirror alive after a retirement until the blit's view is destroyed; the shared handle is not copied.
inline bool SnapshotBindlessAlbedoMirror(uint64_t texture, BindlessAlbedoMirror* snapshot) {
  std::shared_lock lock(g_bindless_albedo.mutex);
  const auto it = g_bindless_albedo.mirror_of_texture.find(texture);
  if (it == g_bindless_albedo.mirror_of_texture.end()) return false;
  *snapshot = {.texture11 = it->second.texture11, .format = it->second.format, .width = it->second.width,
               .height = it->second.height, .mips = it->second.mips, .bytes = it->second.bytes, .slot = it->second.slot};
  return true;
}

// A55 M3: the mirror mip a legacy slice is blitted from: the smallest one at least 2 x slice_size wide (the legacy
// proxy rule, CapturePoolAlphaSource), else the top mip.
inline uint32_t SelectBindlessReblitMip(uint32_t width, uint32_t mips, uint32_t slice_size) {
  uint32_t selected = 0u;
  for (uint32_t level = 1u; level < mips; ++level) {
    if ((std::max)(1u, width >> level) < 2u * slice_size) break;
    selected = level;
  }
  return selected;
}

// Map change, pool reset, material atlas off or rebuilt.
inline void RetireAllBindlessAlbedoMirrors() {
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> released;
  std::unique_lock lock(g_bindless_albedo.mutex);
  for (auto& [texture, mirror] : g_bindless_albedo.mirror_of_texture) RetireBindlessAlbedoMirrorLocked(&mirror, &released);
  g_bindless_albedo.mirror_of_texture.clear();
}

// Heap index and meta of a texture's mirror; 0 and 0 when it has none.
inline void BindlessAlbedoSlotOf(uint64_t texture, uint32_t* bindless_slot, uint32_t* bindless_meta) {
  std::shared_lock lock(g_bindless_albedo.mutex);
  const auto it = g_bindless_albedo.mirror_of_texture.find(texture);
  if (it == g_bindless_albedo.mirror_of_texture.end()) {
    *bindless_slot = 0u;
    *bindless_meta = 0u;
    return;
  }
  *bindless_slot = kBindlessAlbedoHeapBase + it->second.slot;
  *bindless_meta = PackBindlessAlbedoMeta(it->second.mips, it->second.width, it->second.height);
}

// Copies the game texture `source` (single-layer 2D, the game's view format `view_format`) into a new shared mirror on
// the immediate context. Runs at the material-atlas capture, outside g_pool.mutex. A texture that has a mirror is skipped.
// True when the texture has a mirror on return.
inline bool CreateBindlessAlbedoMirror(ID3D11Device* device11, ID3D11DeviceContext* ctx11, ID3D11Resource* source,
                                       uint64_t texture, DXGI_FORMAT view_format, uint32_t mip_cap) {
  if (device11 == nullptr || ctx11 == nullptr || source == nullptr) return false;
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  bool block_compressed = false;
  switch (view_format) {
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
      block_compressed = true;
      break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
      break;
    default: {
      std::unique_lock lock(registry.mutex);
      registry.stats.rejected_format += 1u;
      return false;
    }
  }
  Microsoft::WRL::ComPtr<ID3D11Texture2D> source2d;
  if (FAILED(source->QueryInterface(IID_PPV_ARGS(&source2d)))) return false;
  D3D11_TEXTURE2D_DESC source_desc = {};
  source2d->GetDesc(&source_desc);
  uint32_t top = source_desc.MipLevels - 1u;
  for (uint32_t level = 0u; level < source_desc.MipLevels; ++level) {
    const uint32_t extent = (std::max)((std::max)(1u, source_desc.Width >> level), (std::max)(1u, source_desc.Height >> level));
    if (mip_cap == 0u || extent <= mip_cap) {
      top = level;
      break;
    }
  }
  // A BCn texture's top mip must be a multiple of 4 texels on both axes: back up to a larger mip until it is.
  while (block_compressed && top > 0u && (((source_desc.Width >> top) % 4u) != 0u || ((source_desc.Height >> top) % 4u) != 0u)) {
    top -= 1u;
  }
  const uint32_t width = (std::max)(1u, source_desc.Width >> top);
  const uint32_t height = (std::max)(1u, source_desc.Height >> top);
  const uint32_t mips = source_desc.MipLevels - top;
  uint32_t slot = kBindlessAlbedoCapacity;
  {
    std::unique_lock lock(registry.mutex);
    if (registry.mirror_of_texture.count(texture) != 0u) return true;
    for (uint32_t i = 0u; i < kBindlessAlbedoCapacity; ++i) {
      if (registry.slot_state[i] != BindlessSlotState::FREE) continue;
      slot = i;
      registry.slot_state[i] = BindlessSlotState::LIVE;  // reserved while the mirror is made
      break;
    }
    if (slot == kBindlessAlbedoCapacity) {
      registry.stats.capacity_refused += 1u;
      return false;
    }
  }
  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = mips;
  desc.ArraySize = 1u;
  desc.Format = view_format;
  desc.SampleDesc.Count = 1u;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
  BindlessAlbedoMirror mirror = {.format = view_format, .width = width, .height = height, .mips = mips, .slot = slot};
  HRESULT hr = device11->CreateTexture2D(&desc, nullptr, &mirror.texture11);
  Microsoft::WRL::ComPtr<IDXGIResource1> dxgi_resource;
  if (SUCCEEDED(hr)) {
    for (uint32_t mip = 0u; mip < mips; ++mip) {
      ctx11->CopySubresourceRegion(mirror.texture11.Get(), mip, 0u, 0u, 0u, source,
                                   D3D11CalcSubresource(top + mip, 0u, source_desc.MipLevels), nullptr);
      const auto format = static_cast<reshade::api::format>(view_format);
      const uint32_t mip_width = (std::max)(1u, width >> mip);
      const uint32_t mip_height = (std::max)(1u, height >> mip);
      mirror.bytes += reshade::api::format_slice_pitch(format, reshade::api::format_row_pitch(format, mip_width), mip_height);
    }
    hr = mirror.texture11.As(&dxgi_resource);
  }
  const bool created = SUCCEEDED(hr);
  if (created) {
    hr = dxgi_resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &mirror.shared_handle);
  }
  std::unique_lock lock(registry.mutex);
  if (!created || FAILED(hr)) {
    registry.slot_state[slot] = BindlessSlotState::FREE;
    if (created) {
      registry.stats.handle_failures += 1u;
    } else {
      registry.stats.create_failures += 1u;
    }
    return false;
  }
  if (source_desc.Usage == D3D11_USAGE_IMMUTABLE) registry.stats.immutable_sources += 1u;
  registry.stats.created += 1u;
  registry.stats.copies += mips;
  registry.stats.vram_bytes += mirror.bytes;
  registry.mirror_of_texture[texture] = std::move(mirror);
  return true;
}

}  // namespace falcom_world
