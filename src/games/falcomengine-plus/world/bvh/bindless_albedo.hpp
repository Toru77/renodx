#pragma once

// A55 M1: bindless albedo mirrors. Each t0 texture captured for the material atlas also gets an owned D3D11 copy of its
// mip chain from the first mip at or below the Bindless Mip Cap (a BCn top mip stays 4 x 4 aligned), created
// SHARED_NTHANDLE so the D3D12 path tracer opens it into one SRV slot of its bindless heap region. The registry is the
// slot bookkeeping shared by the capture (D3D11, draw threads) and rt12 (D3D12, render thread): a retired slot that
// rt12 opened is scrubbed to a null SRV by rt12 and reused only once its fence completed.
// A57 M4.5a: D3D11 cannot share every format across devices (BC7/BC4/BC5 lack D3D11_FORMAT_SUPPORT2_SHAREABLE). Such
// a texture is copied into a D3D11 STAGING texture instead (a BindlessStagingJob); rt12 maps it once its copy finished,
// uploads the exact blocks into a native D3D12 texture and only then publishes the slot (PublishBindlessAlbedoMirrors).

#include <algorithm>
#include <array>
#include <bitset>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <include/reshade.hpp>

namespace falcom_world {

inline constexpr uint32_t kBindlessAlbedoHeapBase = 496u;     // after the PT main and water blocks (rt12_backend.hpp static_assert)
inline constexpr uint32_t kBindlessAlbedoCapacity = 2048u;    // SRV slots of the bindless region
inline constexpr uint32_t kBindlessAlbedoSamplers = 16u;      // u x v address modes: wrap, mirror, clamp, mirror once
inline constexpr std::array<uint32_t, 4> kBindlessMipCaps = {256u, 512u, 1024u, 0u};  // PtBindlessMipCap index, 0 = full
inline constexpr uint64_t kBindlessStagingBytesPerFrame = 8ull << 20u;   // staging copies queued by the capture per frame
inline constexpr uint32_t kBindlessStagingTexturesPerFrame = 16u;
inline constexpr uint64_t kBindlessStagingBytesInFlight = 32ull << 20u;  // staging textures not yet uploaded
inline constexpr uint64_t kBindlessUploadRingBytes = 16ull << 20u;       // rt12 UPLOAD ring, one equal segment per PT slot
inline constexpr uint32_t kBindlessFailureCooldownFrames = 600u;         // a failed texture is not retried before this
inline constexpr uint32_t kBindlessMaxMips = 15u;                        // 16384 texels

enum class BindlessSlotState : uint8_t { FREE,
                                         LIVE,
                                         RETIRED,       // its mirror is gone; rt12 has yet to write the null SRV
                                         QUARANTINED };  // null SRV written; reused once slot_fence has completed

struct BindlessAlbedoMirror {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture11;  // the shared mirror; nullptr for a staged (native D3D12) mirror
  HANDLE shared_handle = nullptr;  // closed right after the D3D12 open (or at retirement)
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t mips = 0u;
  uint64_t bytes = 0u;
  uint32_t slot = 0u;      // index in the bindless region (heap index kBindlessAlbedoHeapBase + slot)
  bool opened = false;     // rt12 holds it in its slot
  bool published = false;  // its SRV was written once: materials may address the slot (BindlessAlbedoSlotOf)
};

// A non-shareable texture's mip chain in a D3D11 STAGING copy, waiting for rt12's upload. Its slot is reserved (LIVE).
struct BindlessStagingJob {
  Microsoft::WRL::ComPtr<ID3D11Texture2D> staging;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t mips = 0u;
  uint64_t bytes = 0u;
  uint32_t slot = 0u;
  uint32_t capture_frame = 0u;  // the D3D11 copy was queued this frame; rt12 maps it from the next one
  uint64_t id = 0u;             // tells rt12 a cancelled and re-captured texture from its own job
  bool in_flight = false;       // rt12 is mapping it outside the registry lock
};

struct BindlessAlbedoStats {
  uint64_t created = 0u;
  uint64_t retired = 0u;
  // A58 M4.5a.1: `retired` by cause.
  uint64_t retired_destroyed = 0u;     // the game texture was destroyed
  uint64_t retired_unreferenced = 0u;  // no slice, source copy, mapped key or pending key holds the texture
  uint64_t retired_reset = 0u;         // map change, pool reset, atlas off/rebuilt or rt12 session teardown
  uint64_t copies = 0u;              // CopySubresourceRegion calls (one per mirrored mip)
  uint64_t rejected_format = 0u;     // view format outside the whitelist (depth, planar, video, other)
  uint64_t immutable_sources = 0u;   // IMMUTABLE game textures mirrored (never shared themselves)
  uint64_t create_failures = 0u;
  uint64_t handle_failures = 0u;     // CreateSharedHandle failed
  uint64_t open_failures = 0u;       // D3D12 OpenSharedHandle failed (rt12)
  uint64_t capacity_refused = 0u;    // no free slot
  uint64_t vram_bytes = 0u;          // bytes of the live mirrors
  // A57 M4.5a: the two transports.
  uint64_t created_shared = 0u;      // shareable format: SHARED_NTHANDLE mirror opened by D3D12
  uint64_t created_staged = 0u;      // non-shareable format: STAGING copy uploaded into a native D3D12 texture
  uint64_t staging_pending = 0u;     // staging jobs waiting for their upload (gauge)
  uint64_t staging_bytes = 0u;       // bytes of those jobs (gauge, at most kBindlessStagingBytesInFlight)
  uint64_t staging_deferred = 0u;    // captures refused by a staging budget, uploads deferred by the ring segment
  uint64_t upload_failures = 0u;     // staged map, footprint or D3D12 texture failures
  uint64_t cooldown_skipped = 0u;    // captures refused while the texture's failure cooldown runs
  DXGI_FORMAT first_failure_format = DXGI_FORMAT_UNKNOWN;
  HRESULT first_failure_hr = S_OK;
};

struct BindlessAlbedoRegistry {
  std::shared_mutex mutex;
  std::unordered_map<uint64_t, BindlessAlbedoMirror> mirror_of_texture;  // game texture handle -> mirror
  std::array<BindlessSlotState, kBindlessAlbedoCapacity> slot_state = {};
  std::array<uint64_t, kBindlessAlbedoCapacity> slot_fence = {};  // rt12 fence of a QUARANTINED slot
  std::vector<uint32_t> retired_slots;                            // RETIRED slots in retirement order
  BindlessAlbedoStats stats;
  std::unordered_map<uint64_t, BindlessStagingJob> pending_staging;  // game texture handle -> staged copy
  std::unordered_map<uint64_t, uint32_t> retry_frame_of_texture;     // failure cooldown: first frame of the next try
  std::unordered_map<DXGI_FORMAT, bool> shareable_of_format;         // D3D11_FORMAT_SUPPORT2_SHAREABLE, cached
  uint32_t budget_frame = 0u;
  uint64_t budget_bytes = 0u;
  uint32_t budget_textures = 0u;
  uint64_t next_job_id = 1u;
};
inline BindlessAlbedoRegistry g_bindless_albedo;

// bindless_meta: mip count in bits 0..3, top width - 1 in bits 4..17, top height - 1 in bits 18..31.
inline uint32_t PackBindlessAlbedoMeta(uint32_t mips, uint32_t width, uint32_t height) {
  return (std::min)(mips, 15u) | (((std::min)(width, 16384u) - 1u) << 4u) | (((std::min)(height, 16384u) - 1u) << 18u);
}

// Caller holds the registry lock. Counts a failure, keeps its first format and HRESULT and starts the cooldown.
inline void RecordBindlessFailureLocked(uint64_t texture, DXGI_FORMAT format, HRESULT hr, uint32_t frame) {
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  if (registry.stats.first_failure_hr == S_OK) {
    registry.stats.first_failure_format = format;
    registry.stats.first_failure_hr = FAILED(hr) ? hr : E_FAIL;
  }
  registry.retry_frame_of_texture[texture] = frame + kBindlessFailureCooldownFrames;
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

// Caller holds the registry lock. Drops a staging job; its slot was never written, so it is free at once. A job rt12
// is uploading is recognised as cancelled by its missing id. The staging texture moves to `released` (lock rule).
inline void CancelBindlessStagingLocked(BindlessStagingJob* job,
                                        std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>>* released) {
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  released->push_back(std::move(job->staging));
  registry.slot_state[job->slot] = BindlessSlotState::FREE;
  registry.stats.staging_bytes -= (std::min)(registry.stats.staging_bytes, job->bytes);
}

// A57 M4.5a: drops the texture's staging job, also while rt12 uploads it. True when it had one.
inline bool CancelPendingBindlessStaging(uint64_t texture) {
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> released;
  std::unique_lock lock(g_bindless_albedo.mutex);
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  const auto it = registry.pending_staging.find(texture);
  if (it == registry.pending_staging.end()) return false;
  CancelBindlessStagingLocked(&it->second, &released);
  registry.pending_staging.erase(it);
  registry.stats.staging_pending = registry.pending_staging.size();
  return true;
}

// True when `texture` had a mirror or a staging job (A55 M3: its material mappings must then be dropped as a dead texture).
inline bool RetireBindlessAlbedoMirror(uint64_t texture) {
  const bool had_staging = CancelPendingBindlessStaging(texture);
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> released;
  std::unique_lock lock(g_bindless_albedo.mutex);
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  registry.retry_frame_of_texture.erase(texture);  // a reused handle is a new texture
  const auto it = registry.mirror_of_texture.find(texture);
  if (it == registry.mirror_of_texture.end()) return had_staging;
  RetireBindlessAlbedoMirrorLocked(&it->second, &released);
  registry.stats.retired_destroyed += 1u;
  registry.mirror_of_texture.erase(it);
  return true;
}

// A published mirror: rt12 wrote its SRV, so a material may address it.
inline bool HasBindlessAlbedoMirror(uint64_t texture) {
  std::shared_lock lock(g_bindless_albedo.mutex);
  const auto it = g_bindless_albedo.mirror_of_texture.find(texture);
  return it != g_bindless_albedo.mirror_of_texture.end() && it->second.published;
}

// A57 M4.5a: the capture accepts a texture that has a mirror (published or not) or a staging job: no second copy.
inline bool HasBindlessAlbedoMirrorOrPending(uint64_t texture) {
  std::shared_lock lock(g_bindless_albedo.mutex);
  return g_bindless_albedo.mirror_of_texture.count(texture) != 0u || g_bindless_albedo.pending_staging.count(texture) != 0u;
}

// The game textures with a staging job (A57 M4.5a: pinned by SyncLiveAlbedo while their upload is in flight).
inline void SnapshotPendingBindlessStaging(std::unordered_set<uint64_t>* textures) {
  std::shared_lock lock(g_bindless_albedo.mutex);
  for (const auto& [texture, job] : g_bindless_albedo.pending_staging) textures->insert(texture);
}

// A55 M3: a copy of a texture's mirror for the legacy re-blit (Bindless -> Legacy Atlas). The texture reference keeps
// the D3D11 mirror alive after a retirement until the blit's view is destroyed; the shared handle is not copied.
// A57 M4.5a: a staged mirror has no D3D11 texture (texture11 is nullptr) and cannot be re-blitted.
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
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  for (auto& [texture, job] : registry.pending_staging) CancelBindlessStagingLocked(&job, &released);
  registry.pending_staging.clear();
  registry.stats.staging_pending = 0u;
  registry.retry_frame_of_texture.clear();
  for (auto& [texture, mirror] : registry.mirror_of_texture) RetireBindlessAlbedoMirrorLocked(&mirror, &released);
  registry.stats.retired_reset += registry.mirror_of_texture.size();
  registry.mirror_of_texture.clear();
}

// Heap index and meta of a texture's published mirror; 0 and 0 when it has none.
inline void BindlessAlbedoSlotOf(uint64_t texture, uint32_t* bindless_slot, uint32_t* bindless_meta) {
  std::shared_lock lock(g_bindless_albedo.mutex);
  const auto it = g_bindless_albedo.mirror_of_texture.find(texture);
  if (it == g_bindless_albedo.mirror_of_texture.end() || !it->second.published) {
    *bindless_slot = 0u;
    *bindless_meta = 0u;
    return;
  }
  *bindless_slot = kBindlessAlbedoHeapBase + it->second.slot;
  *bindless_meta = PackBindlessAlbedoMeta(it->second.mips, it->second.width, it->second.height);
}

// A57 M4.5a: whether D3D11 can share `format` across devices (D3D11_FORMAT_SUPPORT2_SHAREABLE; BC7/BC4/BC5 cannot),
// cached per format. CheckFeatureSupport runs outside the lock; a race only repeats the same answer.
inline bool IsD3D11FormatShareable(ID3D11Device* device11, DXGI_FORMAT format) {
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  {
    std::shared_lock lock(registry.mutex);
    const auto it = registry.shareable_of_format.find(format);
    if (it != registry.shareable_of_format.end()) return it->second;
  }
  D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support = {.InFormat = format};
  const bool shareable = SUCCEEDED(device11->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support)))
                         && (support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_SHAREABLE) != 0u;
  std::unique_lock lock(registry.mutex);
  registry.shareable_of_format[format] = shareable;
  return shareable;
}

// Copies the game texture `source` (single-layer 2D, the game's view format `view_format`) on the immediate context
// into a new shared mirror (shareable format) or a staging job (A57 M4.5a). Runs at the material-atlas capture,
// outside g_pool.mutex. A texture that has a mirror or a job is skipped. True when the texture has either on return.
inline bool CreateBindlessAlbedoMirror(ID3D11Device* device11, ID3D11DeviceContext* ctx11, ID3D11Resource* source,
                                       uint64_t texture, DXGI_FORMAT view_format, uint32_t mip_cap, uint32_t frame) {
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
  uint64_t bytes = 0u;
  for (uint32_t mip = 0u; mip < mips; ++mip) {
    const auto format = static_cast<reshade::api::format>(view_format);
    const uint32_t mip_width = (std::max)(1u, width >> mip);
    const uint32_t mip_height = (std::max)(1u, height >> mip);
    bytes += reshade::api::format_slice_pitch(format, reshade::api::format_row_pitch(format, mip_width), mip_height);
  }
  const bool shareable = IsD3D11FormatShareable(device11, view_format);
  uint32_t slot = kBindlessAlbedoCapacity;
  {
    std::unique_lock lock(registry.mutex);
    if (registry.mirror_of_texture.count(texture) != 0u || registry.pending_staging.count(texture) != 0u) return true;
    if (const auto retry = registry.retry_frame_of_texture.find(texture); retry != registry.retry_frame_of_texture.end()) {
      if (frame < retry->second) {
        registry.stats.cooldown_skipped += 1u;
        return false;
      }
      registry.retry_frame_of_texture.erase(retry);
    }
    if (!shareable) {
      if (registry.budget_frame != frame) {
        registry.budget_frame = frame;
        registry.budget_bytes = 0u;
        registry.budget_textures = 0u;
      }
      // A texture larger than a budget is admitted alone (when nothing else is queued) rather than never.
      const bool frame_full = registry.budget_textures >= kBindlessStagingTexturesPerFrame
                              || (registry.budget_bytes != 0u && registry.budget_bytes + bytes > kBindlessStagingBytesPerFrame);
      const bool flight_full = registry.stats.staging_bytes != 0u
                               && registry.stats.staging_bytes + bytes > kBindlessStagingBytesInFlight;
      if (frame_full || flight_full) {
        registry.stats.staging_deferred += 1u;
        return false;
      }
    }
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
    if (!shareable) {
      registry.budget_bytes += bytes;
      registry.budget_textures += 1u;
      registry.stats.staging_bytes += bytes;  // reserved; returned on a failure below
    }
  }
  D3D11_TEXTURE2D_DESC desc = {};
  desc.Width = width;
  desc.Height = height;
  desc.MipLevels = mips;
  desc.ArraySize = 1u;
  desc.Format = view_format;
  desc.SampleDesc.Count = 1u;
  if (shareable) {
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
  } else {
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  }
  Microsoft::WRL::ComPtr<ID3D11Texture2D> copy;
  HRESULT hr = device11->CreateTexture2D(&desc, nullptr, &copy);
  const bool created = SUCCEEDED(hr);
  HANDLE shared_handle = nullptr;
  if (created) {
    for (uint32_t mip = 0u; mip < mips; ++mip) {
      ctx11->CopySubresourceRegion(copy.Get(), mip, 0u, 0u, 0u, source,
                                   D3D11CalcSubresource(top + mip, 0u, source_desc.MipLevels), nullptr);
    }
    if (shareable) {
      Microsoft::WRL::ComPtr<IDXGIResource1> dxgi_resource;
      hr = copy.As(&dxgi_resource);
      if (SUCCEEDED(hr)) hr = dxgi_resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ, nullptr, &shared_handle);
    }
  }
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> released;
  std::unique_lock lock(registry.mutex);
  // A concurrent capture of the same texture may have won the race; this copy is then dropped like a failure.
  const bool duplicate = registry.mirror_of_texture.count(texture) != 0u || registry.pending_staging.count(texture) != 0u;
  if (!created || FAILED(hr) || duplicate) {
    registry.slot_state[slot] = BindlessSlotState::FREE;
    if (!shareable) registry.stats.staging_bytes -= (std::min)(registry.stats.staging_bytes, bytes);
    if (shared_handle != nullptr) CloseHandle(shared_handle);
    released.push_back(std::move(copy));
    if (duplicate) return true;
    if (created) {
      registry.stats.handle_failures += 1u;
    } else {
      registry.stats.create_failures += 1u;
    }
    RecordBindlessFailureLocked(texture, view_format, hr, frame);
    return false;
  }
  if (source_desc.Usage == D3D11_USAGE_IMMUTABLE) registry.stats.immutable_sources += 1u;
  registry.stats.copies += mips;
  if (shareable) {
    registry.stats.created += 1u;
    registry.stats.created_shared += 1u;
    registry.stats.vram_bytes += bytes;
    registry.mirror_of_texture[texture] = {.texture11 = std::move(copy), .shared_handle = shared_handle, .format = view_format,
                                           .width = width, .height = height, .mips = mips, .bytes = bytes, .slot = slot};
  } else {
    registry.pending_staging[texture] = {.staging = std::move(copy), .format = view_format, .width = width, .height = height,
                                         .mips = mips, .bytes = bytes, .slot = slot, .capture_frame = frame,
                                         .id = registry.next_job_id++};
    registry.stats.staging_pending = registry.pending_staging.size();
  }
  return true;
}

// rt12 (render thread, D3D12 command list open): opens new shared mirrors into their slot (COMMON ->
// NON_PIXEL_SHADER_RESOURCE barrier once) and uploads staging jobs queued before `frame` (A57 M4.5a): Map with
// DO_NOT_WAIT, copy their exact blocks into the upload segment [upload_offset, upload_offset + upload_bytes), which the
// caller guarantees the GPU no longer reads, CopyTextureRegion into a native DEFAULT texture, barrier to
// NON_PIXEL_SHADER_RESOURCE, SRV. A slot is published only once its SRV is written. Barriers are appended to
// `barriers` for the caller to record after the copies.
inline void PublishBindlessAlbedoMirrors(ID3D11DeviceContext* ctx11, ID3D12Device* device12, ID3D12GraphicsCommandList* list,
                                         uint32_t frame, ID3D12Resource* upload, uint8_t* upload_data, uint64_t upload_offset,
                                         uint64_t upload_bytes, D3D12_CPU_DESCRIPTOR_HANDLE region_cpu, uint32_t descriptor_size,
                                         std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, kBindlessAlbedoCapacity>* textures,
                                         std::bitset<kBindlessAlbedoCapacity>* transitioned,
                                         std::vector<D3D12_RESOURCE_BARRIER>* barriers) {
  BindlessAlbedoRegistry& registry = g_bindless_albedo;
  const auto slot_cpu = [&region_cpu, descriptor_size](uint32_t slot) {
    D3D12_CPU_DESCRIPTOR_HANDLE handle = region_cpu;
    handle.ptr += static_cast<SIZE_T>(slot) * descriptor_size;
    return handle;
  };
  const auto to_shader_resource = [barriers](ID3D12Resource* resource, D3D12_RESOURCE_STATES before) {
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    barriers->push_back(barrier);
  };
  const auto write_srv = [&](ID3D12Resource* resource, DXGI_FORMAT format, uint32_t mips, uint32_t slot) {
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = format;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = mips;
    device12->CreateShaderResourceView(resource, &srv, slot_cpu(slot));
  };
  enum class Outcome : uint8_t { NOT_READY, DEFERRED, FAILED, READY };
  struct Upload {
    uint64_t texture = 0u;
    BindlessStagingJob job;  // copy: keeps the staging texture alive outside the lock
    Outcome outcome = Outcome::NOT_READY;
    HRESULT hr = S_OK;
    Microsoft::WRL::ComPtr<ID3D12Resource> texture12;
    std::array<D3D12_PLACED_SUBRESOURCE_FOOTPRINT, kBindlessMaxMips> layouts = {};
  };
  std::vector<Upload> uploads;
  std::vector<Microsoft::WRL::ComPtr<ID3D11Texture2D>> released;
  {
    std::unique_lock lock(registry.mutex);
    for (auto& [texture, mirror] : registry.mirror_of_texture) {
      if (mirror.opened || mirror.shared_handle == nullptr) continue;
      Microsoft::WRL::ComPtr<ID3D12Resource> texture12;
      const HRESULT open_hr = device12->OpenSharedHandle(mirror.shared_handle, IID_PPV_ARGS(&texture12));
      CloseHandle(mirror.shared_handle);
      mirror.shared_handle = nullptr;
      if (FAILED(open_hr)) {
        registry.stats.open_failures += 1u;
        RecordBindlessFailureLocked(texture, mirror.format, open_hr, frame);
        continue;
      }
      write_srv(texture12.Get(), mirror.format, mirror.mips, mirror.slot);
      if (!transitioned->test(mirror.slot)) {
        to_shader_resource(texture12.Get(), D3D12_RESOURCE_STATE_COMMON);
        transitioned->set(mirror.slot);
      }
      (*textures)[mirror.slot] = texture12;
      mirror.opened = true;
      mirror.published = true;
    }
    for (auto& [texture, job] : registry.pending_staging) {
      if (uploads.size() >= kBindlessStagingTexturesPerFrame) break;
      if (job.in_flight || job.capture_frame >= frame) continue;
      job.in_flight = true;
      uploads.push_back({.texture = texture, .job = job});
    }
  }
  uint64_t cursor = 0u;
  for (Upload& entry : uploads) {
    const BindlessStagingJob& job = entry.job;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = job.width;
    desc.Height = job.height;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels = static_cast<UINT16>(job.mips);
    desc.Format = job.format;
    desc.SampleDesc.Count = 1u;
    if (job.mips > kBindlessMaxMips) {
      entry.outcome = Outcome::FAILED;
      entry.hr = E_INVALIDARG;
      continue;
    }
    const uint64_t base = (cursor + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u) & ~uint64_t{D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1u};
    std::array<UINT, kBindlessMaxMips> rows = {};
    std::array<UINT64, kBindlessMaxMips> row_bytes = {};
    UINT64 total = 0u;
    device12->GetCopyableFootprints(&desc, 0u, job.mips, upload_offset + base, entry.layouts.data(), rows.data(),
                                    row_bytes.data(), &total);
    if (total == UINT64_MAX) {
      entry.outcome = Outcome::FAILED;
      entry.hr = E_INVALIDARG;
      continue;
    }
    if (base + total > upload_bytes) {
      entry.outcome = Outcome::DEFERRED;  // the next frame's segment starts empty
      continue;
    }
    entry.outcome = Outcome::READY;
    for (uint32_t mip = 0u; mip < job.mips; ++mip) {
      D3D11_MAPPED_SUBRESOURCE mapped = {};
      const HRESULT map_hr = ctx11->Map(job.staging.Get(), mip, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
      if (map_hr == DXGI_ERROR_WAS_STILL_DRAWING) {
        entry.outcome = Outcome::NOT_READY;
        break;
      }
      if (FAILED(map_hr)) {
        entry.outcome = Outcome::FAILED;
        entry.hr = map_hr;
        break;
      }
      const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& layout = entry.layouts[mip];
      for (UINT row = 0u; row < rows[mip]; ++row) {
        std::memcpy(upload_data + layout.Offset + static_cast<uint64_t>(row) * layout.Footprint.RowPitch,
                    static_cast<const uint8_t*>(mapped.pData) + static_cast<uint64_t>(row) * mapped.RowPitch,
                    static_cast<size_t>(row_bytes[mip]));
      }
      ctx11->Unmap(job.staging.Get(), mip);
    }
    if (entry.outcome != Outcome::READY) continue;
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    entry.hr = device12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 IID_PPV_ARGS(&entry.texture12));
    if (FAILED(entry.hr)) {
      entry.outcome = Outcome::FAILED;
      continue;
    }
    cursor = base + total;
  }
  std::unique_lock lock(registry.mutex);
  for (Upload& entry : uploads) {
    const auto it = registry.pending_staging.find(entry.texture);
    if (it == registry.pending_staging.end() || it->second.id != entry.job.id) continue;  // cancelled meanwhile
    BindlessStagingJob& job = it->second;
    switch (entry.outcome) {
      case Outcome::NOT_READY:
        job.in_flight = false;
        continue;
      case Outcome::DEFERRED:
        job.in_flight = false;
        registry.stats.staging_deferred += 1u;
        continue;
      case Outcome::FAILED:
        registry.stats.upload_failures += 1u;
        RecordBindlessFailureLocked(entry.texture, job.format, entry.hr, frame);
        CancelBindlessStagingLocked(&job, &released);
        registry.pending_staging.erase(it);
        continue;
      case Outcome::READY:
        break;
    }
    for (uint32_t mip = 0u; mip < job.mips; ++mip) {
      D3D12_TEXTURE_COPY_LOCATION destination = {};
      destination.pResource = entry.texture12.Get();
      destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      destination.SubresourceIndex = mip;
      D3D12_TEXTURE_COPY_LOCATION source = {};
      source.pResource = upload;
      source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      source.PlacedFootprint = entry.layouts[mip];
      list->CopyTextureRegion(&destination, 0u, 0u, 0u, &source, nullptr);
    }
    to_shader_resource(entry.texture12.Get(), D3D12_RESOURCE_STATE_COPY_DEST);
    write_srv(entry.texture12.Get(), job.format, job.mips, job.slot);
    (*textures)[job.slot] = entry.texture12;
    transitioned->set(job.slot);
    registry.stats.created += 1u;
    registry.stats.created_staged += 1u;
    registry.stats.vram_bytes += job.bytes;
    registry.stats.staging_bytes -= (std::min)(registry.stats.staging_bytes, job.bytes);
    registry.mirror_of_texture[entry.texture] = {.format = job.format, .width = job.width, .height = job.height,
                                                 .mips = job.mips, .bytes = job.bytes, .slot = job.slot, .opened = true,
                                                 .published = true};
    released.push_back(std::move(job.staging));
    registry.pending_staging.erase(it);
  }
  registry.stats.staging_pending = registry.pending_staging.size();
}

}  // namespace falcom_world
