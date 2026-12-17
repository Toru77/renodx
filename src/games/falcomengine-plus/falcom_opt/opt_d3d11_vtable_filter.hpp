#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

#include <MinHook.h>

#include <include/reshade.hpp>

#include "./opt_report.hpp"
#include "./opt_shadow_timeslice.hpp"

namespace falcom_opt::vtable_filter {

inline float g_enabled_setting = 1.f;
inline std::atomic<bool> g_enabled{true};
inline std::atomic<uint64_t> g_shadow_generation{1u};

inline void SyncEnabled() {
  const bool enabled = g_enabled_setting >= 0.5f;
  if (g_enabled.load(std::memory_order_acquire) == enabled) return;
  if (g_enabled.exchange(enabled, std::memory_order_acq_rel) == enabled) return;
  g_shadow_generation.fetch_add(1u, std::memory_order_release);
}

struct ContextShadow {
  ID3D11VertexShader* vs = nullptr;
  ID3D11PixelShader* ps = nullptr;
  ID3D11ComputeShader* cs = nullptr;
  bool vs_valid = false;
  bool ps_valid = false;
  bool cs_valid = false;

  ID3D11InputLayout* il = nullptr;
  bool il_valid = false;
  D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  bool topo_valid = false;
  ID3D11Buffer* ib = nullptr;
  DXGI_FORMAT ib_format = DXGI_FORMAT_UNKNOWN;
  uint32_t ib_offset = 0u;
  bool ib_valid = false;
  std::array<ID3D11Buffer*, 32> vbs{};
  std::array<uint32_t, 32> vb_strides{};
  std::array<uint32_t, 32> vb_offsets{};
  uint32_t vb_valid_mask = 0u;

  ID3D11BlendState* blend_state = nullptr;
  std::array<float, 4> blend_factor = {1.f, 1.f, 1.f, 1.f};
  uint32_t sample_mask = 0u;
  bool blend_valid = false;
  ID3D11DepthStencilState* dss = nullptr;
  uint32_t stencil_ref = 0u;
  bool dss_valid = false;
  ID3D11RasterizerState* rs = nullptr;
  bool rs_valid = false;

  std::array<ID3D11Buffer*, 14> vs_cbs{};
  std::array<ID3D11Buffer*, 14> ps_cbs{};
  std::array<ID3D11Buffer*, 14> cs_cbs{};
  uint16_t vs_cb_mask = 0u;
  uint16_t ps_cb_mask = 0u;
  uint16_t cs_cb_mask = 0u;

  std::array<ID3D11ShaderResourceView*, 32> vs_srvs{};
  std::array<ID3D11ShaderResourceView*, 32> ps_srvs{};
  std::array<ID3D11ShaderResourceView*, 32> cs_srvs{};
  uint32_t vs_srv_mask = 0u;
  uint32_t ps_srv_mask = 0u;
  uint32_t cs_srv_mask = 0u;

  std::array<ID3D11SamplerState*, 16> vs_samplers{};
  std::array<ID3D11SamplerState*, 16> ps_samplers{};
  std::array<ID3D11SamplerState*, 16> cs_samplers{};
  uint16_t vs_smp_mask = 0u;
  uint16_t ps_smp_mask = 0u;
  uint16_t cs_smp_mask = 0u;

  void Reset() { *this = ContextShadow{}; }
};

inline ContextShadow g_shadow;

struct FilterCounters {
  uint64_t shader_elided = 0u;
  uint64_t shader_total = 0u;
  uint64_t state_elided = 0u;
  uint64_t state_total = 0u;
  uint64_t srv_elided = 0u;
  uint64_t srv_total = 0u;
  uint64_t cbv_elided = 0u;
  uint64_t cbv_total = 0u;
  uint64_t smp_elided = 0u;
  uint64_t smp_total = 0u;
  uint64_t ia_elided = 0u;
  uint64_t ia_total = 0u;
  uint64_t cb_upd_elided = 0u;
  uint64_t cb_upd_total = 0u;
};

struct FilterStats {
  FilterCounters frame;
  FilterCounters last_frame;
  FilterCounters total;
};

// Written only by immediate-context vtable hooks; read and reset on the present thread.
inline FilterStats g_stats;

struct CbShadowEntry {
  bool is_cb = false;
  bool valid = false;
  uint32_t byte_width = 0u;
  std::vector<uint8_t> bytes;
};

enum class CbSlotState : uint8_t {
  EMPTY = 0u,
  OCCUPIED = 1u,
  TOMBSTONE = 2u,
};

struct CbCacheSlot {
  ID3D11Resource* resource = nullptr;
  CbSlotState state = CbSlotState::EMPTY;
  CbShadowEntry entry{};
};

inline constexpr uint32_t CB_CACHE_CAPACITY = 512u;

// Immediate-context thread only.
inline std::array<CbCacheSlot, CB_CACHE_CAPACITY> g_cb_cache{};
inline uint32_t g_cb_cache_used = 0u;

inline uint32_t HashCbResource(ID3D11Resource* resource) {
  return static_cast<uint32_t>(((reinterpret_cast<uintptr_t>(resource) >> 4u) * 11400714819323198485ull) >> 55u)
         & (CB_CACHE_CAPACITY - 1u);
}

inline void ClearCbCache() {
  for (CbCacheSlot& slot : g_cb_cache) {
    slot.resource = nullptr;
    slot.state = CbSlotState::EMPTY;
    slot.entry.is_cb = false;
    slot.entry.valid = false;
    slot.entry.byte_width = 0u;
  }
  g_cb_cache_used = 0u;
}

inline CbShadowEntry* FindCbEntry(ID3D11Resource* resource) {
  if (resource == nullptr) return nullptr;
  uint32_t index = HashCbResource(resource);
  for (uint32_t probe = 0u; probe < CB_CACHE_CAPACITY; ++probe) {
    CbCacheSlot& slot = g_cb_cache[index];
    if (slot.state == CbSlotState::EMPTY) return nullptr;
    if (slot.state == CbSlotState::OCCUPIED && slot.resource == resource) return &slot.entry;
    index = (index + 1u) & (CB_CACHE_CAPACITY - 1u);
  }
  return nullptr;
}

inline CbShadowEntry* FindOrInsertCbEntry(ID3D11Resource* resource, bool* out_inserted) {
  if (resource == nullptr || out_inserted == nullptr) return nullptr;
  if (g_cb_cache_used >= 384u) {
    ClearCbCache();
  }
  const uint32_t start_index = HashCbResource(resource);
  uint32_t first_tombstone = CB_CACHE_CAPACITY;
  CbCacheSlot* target = nullptr;
  for (uint32_t probe = 0u; probe < CB_CACHE_CAPACITY; ++probe) {
    const uint32_t index = (start_index + probe) & (CB_CACHE_CAPACITY - 1u);
    CbCacheSlot& slot = g_cb_cache[index];
    if (slot.state == CbSlotState::EMPTY) {
      target = (first_tombstone != CB_CACHE_CAPACITY ? &g_cb_cache[first_tombstone] : &slot);
      break;
    }
    if (slot.state == CbSlotState::TOMBSTONE) {
      if (first_tombstone == CB_CACHE_CAPACITY) {
        first_tombstone = index;
      }
      continue;
    }
    if (slot.resource == resource) {
      *out_inserted = false;
      return &slot.entry;
    }
  }
  if (target == nullptr && first_tombstone != CB_CACHE_CAPACITY) {
    target = &g_cb_cache[first_tombstone];
  }
  if (target == nullptr) return nullptr;
  if (target->state == CbSlotState::EMPTY) {
    g_cb_cache_used += 1u;
  }
  target->resource = resource;
  target->state = CbSlotState::OCCUPIED;
  target->entry.is_cb = false;
  target->entry.valid = false;
  target->entry.byte_width = 0u;
  *out_inserted = true;
  return &target->entry;
}

inline void InvalidateCbEntry(ID3D11Resource* resource) {
  CbShadowEntry* entry = FindCbEntry(resource);
  if (entry != nullptr) {
    entry->valid = false;
  }
}

inline std::shared_mutex g_destroy_mutex;
inline std::vector<ID3D11Resource*> g_destroyed_queue;
inline std::atomic<bool> g_has_destroyed{false};

inline std::atomic<ID3D11DeviceContext*> g_immediate_ctx{nullptr};
inline std::atomic<void*> g_present_vtable{nullptr};
inline std::atomic<void*> g_present_ctx{nullptr};
inline std::atomic<void*> g_draw_vtable{nullptr};
inline std::atomic<void*> g_draw_ctx{nullptr};
inline std::atomic<int32_t> g_draw_ctx_type{-1};
inline std::atomic<uint64_t> g_deferred_skipped{0u};
inline std::vector<void*> g_hooked_targets;
inline std::atomic<bool> g_hooks_installed{false};
inline std::atomic<uint32_t> g_installed_hook_count{0u};
inline std::atomic<uint64_t> g_ctx_rebound_count{0u};
inline std::shared_mutex g_install_mutex;
inline uint64_t g_seen_shadow_generation = 1u;

inline void DrainDestroyedCbs() {
  std::vector<ID3D11Resource*> destroyed;
  {
    const std::unique_lock lock(g_destroy_mutex);
    destroyed.swap(g_destroyed_queue);
    g_has_destroyed.store(false, std::memory_order_release);
  }
  for (ID3D11Resource* resource : destroyed) {
    if (resource == nullptr) continue;
    uint32_t index = HashCbResource(resource);
    for (uint32_t probe = 0u; probe < CB_CACHE_CAPACITY; ++probe) {
      CbCacheSlot& slot = g_cb_cache[index];
      if (slot.state == CbSlotState::EMPTY) break;
      if (slot.state == CbSlotState::OCCUPIED && slot.resource == resource) {
        slot.resource = nullptr;
        slot.state = CbSlotState::TOMBSTONE;
        slot.entry.valid = false;
        slot.entry.is_cb = false;
        break;
      }
      index = (index + 1u) & (CB_CACHE_CAPACITY - 1u);
    }
  }
}

inline bool IsFilterActive(ID3D11DeviceContext* self) {
  if (!g_enabled.load(std::memory_order_acquire) || self == nullptr) return false;
  ID3D11DeviceContext* expected = g_immediate_ctx.load(std::memory_order_relaxed);
  if (self != expected) {
    if (self->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      g_deferred_skipped.fetch_add(1u, std::memory_order_relaxed);
      return false;
    }
    g_immediate_ctx.store(self, std::memory_order_relaxed);
    g_ctx_rebound_count.fetch_add(1u, std::memory_order_relaxed);
    g_shadow.Reset();
  }
  const uint64_t generation = g_shadow_generation.load(std::memory_order_acquire);
  if (g_seen_shadow_generation != generation) {
    g_seen_shadow_generation = generation;
    g_shadow.Reset();
    ClearCbCache();
  }
  return true;
}

template <typename Pointer, std::size_t N, typename Mask>
inline bool TryElideBindingRange(std::array<Pointer, N>* cache, Mask* valid_mask, uint32_t start_slot,
                                 uint32_t count, Pointer const* values) {
  if (count == 0u || start_slot >= N) return false;
  if (values == nullptr || count > N - start_slot) {
    const uint32_t end_slot = (count > N - start_slot ? static_cast<uint32_t>(N) : start_slot + count);
    for (uint32_t slot = start_slot; slot < end_slot; ++slot) {
      *valid_mask = static_cast<Mask>(*valid_mask & ~static_cast<Mask>(uint32_t{1u} << slot));
    }
    return false;
  }
  bool matches = true;
  for (uint32_t index = 0u; index < count; ++index) {
    const uint32_t slot = start_slot + index;
    const Mask bit = static_cast<Mask>(uint32_t{1u} << slot);
    if ((*valid_mask & bit) == 0u || (*cache)[slot] != values[index]) {
      matches = false;
      break;
    }
  }
  if (matches) return true;
  for (uint32_t index = 0u; index < count; ++index) {
    const uint32_t slot = start_slot + index;
    (*cache)[slot] = values[index];
    *valid_mask = static_cast<Mask>(*valid_mask | static_cast<Mask>(uint32_t{1u} << slot));
  }
  return false;
}

using SetConstantBuffersFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11Buffer* const*);
using SetShaderResourcesFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11ShaderResourceView* const*);
using SetSamplersFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11SamplerState* const*);
using SetVertexShaderFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11VertexShader*, ID3D11ClassInstance* const*, UINT);
using SetPixelShaderFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11PixelShader*, ID3D11ClassInstance* const*, UINT);
using SetComputeShaderFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11ComputeShader*, ID3D11ClassInstance* const*, UINT);
using MapFn =
    HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE*);
using UnmapFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT);
using SetInputLayoutFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11InputLayout*);
using SetVertexBuffersFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11Buffer* const*, const UINT*, const UINT*);
using SetIndexBufferFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Buffer*, DXGI_FORMAT, UINT);
using SetPrimitiveTopologyFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, D3D11_PRIMITIVE_TOPOLOGY);
using OMSetRenderTargetsFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
using OMSetRenderTargetsAndUnorderedAccessViewsFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, ID3D11RenderTargetView* const*, ID3D11DepthStencilView*, UINT,
                             UINT, ID3D11UnorderedAccessView* const*, const UINT*);
using OMSetBlendStateFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11BlendState*, const FLOAT*, UINT);
using OMSetDepthStencilStateFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilState*, UINT);
using RSSetStateFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11RasterizerState*);
using CopySubresourceRegionFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, UINT, UINT, UINT,
                                                          ID3D11Resource*, UINT, const D3D11_BOX*);
using CopyResourceFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, ID3D11Resource*);
using UpdateSubresourceFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, const D3D11_BOX*,
                                                      const void*, UINT, UINT);
using ExecuteCommandListFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11CommandList*, BOOL);
using CSUnorderedAccessViewsFn =
    void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11UnorderedAccessView* const*, const UINT*);
using ClearStateFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*);
using DrawIndexedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
using DrawFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using DrawIndexedInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
using DrawInstancedFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
using DrawIndexedInstancedIndirectFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
using DrawInstancedIndirectFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
using ClearDepthStencilViewFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);

struct OrigVtable {
  SetConstantBuffersFn vs_set_constant_buffers = nullptr;
  SetShaderResourcesFn ps_set_shader_resources = nullptr;
  SetPixelShaderFn ps_set_shader = nullptr;
  SetSamplersFn ps_set_samplers = nullptr;
  SetVertexShaderFn vs_set_shader = nullptr;
  MapFn map = nullptr;
  UnmapFn unmap = nullptr;
  SetConstantBuffersFn ps_set_constant_buffers = nullptr;
  SetInputLayoutFn ia_set_input_layout = nullptr;
  SetVertexBuffersFn ia_set_vertex_buffers = nullptr;
  SetIndexBufferFn ia_set_index_buffer = nullptr;
  SetPrimitiveTopologyFn ia_set_primitive_topology = nullptr;
  SetShaderResourcesFn vs_set_shader_resources = nullptr;
  SetSamplersFn vs_set_samplers = nullptr;
  OMSetRenderTargetsFn om_set_render_targets = nullptr;
  OMSetRenderTargetsAndUnorderedAccessViewsFn om_set_render_targets_and_unordered_access_views = nullptr;
  OMSetBlendStateFn om_set_blend_state = nullptr;
  OMSetDepthStencilStateFn om_set_depth_stencil_state = nullptr;
  RSSetStateFn rs_set_state = nullptr;
  CopySubresourceRegionFn copy_subresource_region = nullptr;
  CopyResourceFn copy_resource = nullptr;
  UpdateSubresourceFn update_subresource = nullptr;
  ExecuteCommandListFn execute_command_list = nullptr;
  SetShaderResourcesFn cs_set_shader_resources = nullptr;
  CSUnorderedAccessViewsFn cs_set_unordered_access_views = nullptr;
  SetComputeShaderFn cs_set_shader = nullptr;
  SetSamplersFn cs_set_samplers = nullptr;
  SetConstantBuffersFn cs_set_constant_buffers = nullptr;
  ClearStateFn clear_state = nullptr;
  DrawIndexedFn draw_indexed = nullptr;
  DrawFn draw = nullptr;
  DrawIndexedInstancedFn draw_indexed_instanced = nullptr;
  DrawInstancedFn draw_instanced = nullptr;
  DrawIndexedInstancedIndirectFn draw_indexed_instanced_indirect = nullptr;
  DrawInstancedIndirectFn draw_instanced_indirect = nullptr;
  ClearDepthStencilViewFn clear_depth_stencil_view = nullptr;
};

inline OrigVtable g_orig;

inline void STDMETHODCALLTYPE Hook_VSSetConstantBuffers(ID3D11DeviceContext* self, UINT start_slot, UINT num_buffers,
                                                         ID3D11Buffer* const* buffers) {
  if (!IsFilterActive(self)) return g_orig.vs_set_constant_buffers(self, start_slot, num_buffers, buffers);
  g_stats.frame.cbv_total += 1u;
  if (TryElideBindingRange(&g_shadow.vs_cbs, &g_shadow.vs_cb_mask, start_slot, num_buffers, buffers)) {
    g_stats.frame.cbv_elided += 1u;
    return;
  }
  g_orig.vs_set_constant_buffers(self, start_slot, num_buffers, buffers);
}

inline void STDMETHODCALLTYPE Hook_PSSetShaderResources(ID3D11DeviceContext* self, UINT start_slot, UINT num_views,
                                                         ID3D11ShaderResourceView* const* views) {
  if (!IsFilterActive(self)) return g_orig.ps_set_shader_resources(self, start_slot, num_views, views);
  g_stats.frame.srv_total += 1u;
  if (TryElideBindingRange(&g_shadow.ps_srvs, &g_shadow.ps_srv_mask, start_slot, num_views, views)) {
    g_stats.frame.srv_elided += 1u;
    return;
  }
  g_orig.ps_set_shader_resources(self, start_slot, num_views, views);
}

inline void STDMETHODCALLTYPE Hook_PSSetShader(ID3D11DeviceContext* self, ID3D11PixelShader* shader,
                                                ID3D11ClassInstance* const* class_instances,
                                                UINT num_class_instances) {
  if (!IsFilterActive(self)) return g_orig.ps_set_shader(self, shader, class_instances, num_class_instances);
  g_stats.frame.shader_total += 1u;
  if (num_class_instances != 0u || class_instances != nullptr) {
    g_shadow.ps_valid = false;
    return g_orig.ps_set_shader(self, shader, class_instances, num_class_instances);
  }
  if (g_shadow.ps_valid && g_shadow.ps == shader) {
    g_stats.frame.shader_elided += 1u;
    return;
  }
  g_shadow.ps = shader;
  g_shadow.ps_valid = true;
  g_orig.ps_set_shader(self, shader, class_instances, num_class_instances);
}

inline void STDMETHODCALLTYPE Hook_PSSetSamplers(ID3D11DeviceContext* self, UINT start_slot, UINT num_samplers,
                                                  ID3D11SamplerState* const* samplers) {
  if (!IsFilterActive(self)) return g_orig.ps_set_samplers(self, start_slot, num_samplers, samplers);
  g_stats.frame.smp_total += 1u;
  if (TryElideBindingRange(&g_shadow.ps_samplers, &g_shadow.ps_smp_mask, start_slot, num_samplers, samplers)) {
    g_stats.frame.smp_elided += 1u;
    return;
  }
  g_orig.ps_set_samplers(self, start_slot, num_samplers, samplers);
}

inline void STDMETHODCALLTYPE Hook_VSSetShader(ID3D11DeviceContext* self, ID3D11VertexShader* shader,
                                                ID3D11ClassInstance* const* class_instances,
                                                UINT num_class_instances) {
  if (!IsFilterActive(self)) return g_orig.vs_set_shader(self, shader, class_instances, num_class_instances);
  g_stats.frame.shader_total += 1u;
  if (num_class_instances != 0u || class_instances != nullptr) {
    g_shadow.vs_valid = false;
    return g_orig.vs_set_shader(self, shader, class_instances, num_class_instances);
  }
  if (g_shadow.vs_valid && g_shadow.vs == shader) {
    g_stats.frame.shader_elided += 1u;
    return;
  }
  g_shadow.vs = shader;
  g_shadow.vs_valid = true;
  g_orig.vs_set_shader(self, shader, class_instances, num_class_instances);
}

inline void STDMETHODCALLTYPE Hook_PSSetConstantBuffers(ID3D11DeviceContext* self, UINT start_slot,
                                                         UINT num_buffers, ID3D11Buffer* const* buffers) {
  if (!IsFilterActive(self)) return g_orig.ps_set_constant_buffers(self, start_slot, num_buffers, buffers);
  g_stats.frame.cbv_total += 1u;
  if (TryElideBindingRange(&g_shadow.ps_cbs, &g_shadow.ps_cb_mask, start_slot, num_buffers, buffers)) {
    g_stats.frame.cbv_elided += 1u;
    return;
  }
  g_orig.ps_set_constant_buffers(self, start_slot, num_buffers, buffers);
}

inline void STDMETHODCALLTYPE Hook_IASetInputLayout(ID3D11DeviceContext* self, ID3D11InputLayout* input_layout) {
  if (!IsFilterActive(self)) return g_orig.ia_set_input_layout(self, input_layout);
  g_stats.frame.ia_total += 1u;
  if (g_shadow.il_valid && g_shadow.il == input_layout) {
    g_stats.frame.ia_elided += 1u;
    return;
  }
  g_shadow.il = input_layout;
  g_shadow.il_valid = true;
  g_orig.ia_set_input_layout(self, input_layout);
}

inline void STDMETHODCALLTYPE Hook_IASetVertexBuffers(ID3D11DeviceContext* self, UINT start_slot, UINT num_buffers,
                                                      ID3D11Buffer* const* buffers, const UINT* strides,
                                                      const UINT* offsets) {
  if (!IsFilterActive(self)) {
    return g_orig.ia_set_vertex_buffers(self, start_slot, num_buffers, buffers, strides, offsets);
  }
  g_stats.frame.ia_total += 1u;
  if (start_slot >= 32u || num_buffers == 0u) {
    return g_orig.ia_set_vertex_buffers(self, start_slot, num_buffers, buffers, strides, offsets);
  }
  if (num_buffers > 32u - start_slot || buffers == nullptr || strides == nullptr || offsets == nullptr) {
    const uint32_t end_slot = (num_buffers > 32u - start_slot ? 32u : start_slot + num_buffers);
    for (uint32_t slot = start_slot; slot < end_slot; ++slot) {
      g_shadow.vb_valid_mask &= ~(uint32_t{1u} << slot);
    }
    return g_orig.ia_set_vertex_buffers(self, start_slot, num_buffers, buffers, strides, offsets);
  }
  bool matches = true;
  for (uint32_t index = 0u; index < num_buffers; ++index) {
    const uint32_t slot = start_slot + index;
    const uint32_t bit = uint32_t{1u} << slot;
    if ((g_shadow.vb_valid_mask & bit) == 0u || g_shadow.vbs[slot] != buffers[index]
        || g_shadow.vb_strides[slot] != strides[index] || g_shadow.vb_offsets[slot] != offsets[index]) {
      matches = false;
      break;
    }
  }
  if (matches) {
    g_stats.frame.ia_elided += 1u;
    return;
  }
  for (uint32_t index = 0u; index < num_buffers; ++index) {
    const uint32_t slot = start_slot + index;
    g_shadow.vbs[slot] = buffers[index];
    g_shadow.vb_strides[slot] = strides[index];
    g_shadow.vb_offsets[slot] = offsets[index];
    g_shadow.vb_valid_mask |= uint32_t{1u} << slot;
  }
  g_orig.ia_set_vertex_buffers(self, start_slot, num_buffers, buffers, strides, offsets);
}

inline void STDMETHODCALLTYPE Hook_IASetIndexBuffer(ID3D11DeviceContext* self, ID3D11Buffer* buffer,
                                                     DXGI_FORMAT format, UINT offset) {
  if (!IsFilterActive(self)) return g_orig.ia_set_index_buffer(self, buffer, format, offset);
  g_stats.frame.ia_total += 1u;
  if (g_shadow.ib_valid && g_shadow.ib == buffer && g_shadow.ib_format == format && g_shadow.ib_offset == offset) {
    g_stats.frame.ia_elided += 1u;
    return;
  }
  g_shadow.ib = buffer;
  g_shadow.ib_format = format;
  g_shadow.ib_offset = offset;
  g_shadow.ib_valid = true;
  g_orig.ia_set_index_buffer(self, buffer, format, offset);
}

inline void STDMETHODCALLTYPE Hook_IASetPrimitiveTopology(ID3D11DeviceContext* self,
                                                           D3D11_PRIMITIVE_TOPOLOGY topology) {
  if (!IsFilterActive(self)) return g_orig.ia_set_primitive_topology(self, topology);
  g_stats.frame.ia_total += 1u;
  if (g_shadow.topo_valid && g_shadow.topo == topology) {
    g_stats.frame.ia_elided += 1u;
    return;
  }
  g_shadow.topo = topology;
  g_shadow.topo_valid = true;
  g_orig.ia_set_primitive_topology(self, topology);
}

inline void STDMETHODCALLTYPE Hook_VSSetShaderResources(ID3D11DeviceContext* self, UINT start_slot, UINT num_views,
                                                         ID3D11ShaderResourceView* const* views) {
  if (!IsFilterActive(self)) return g_orig.vs_set_shader_resources(self, start_slot, num_views, views);
  g_stats.frame.srv_total += 1u;
  if (TryElideBindingRange(&g_shadow.vs_srvs, &g_shadow.vs_srv_mask, start_slot, num_views, views)) {
    g_stats.frame.srv_elided += 1u;
    return;
  }
  g_orig.vs_set_shader_resources(self, start_slot, num_views, views);
}

inline void STDMETHODCALLTYPE Hook_VSSetSamplers(ID3D11DeviceContext* self, UINT start_slot, UINT num_samplers,
                                                  ID3D11SamplerState* const* samplers) {
  if (!IsFilterActive(self)) return g_orig.vs_set_samplers(self, start_slot, num_samplers, samplers);
  g_stats.frame.smp_total += 1u;
  if (TryElideBindingRange(&g_shadow.vs_samplers, &g_shadow.vs_smp_mask, start_slot, num_samplers, samplers)) {
    g_stats.frame.smp_elided += 1u;
    return;
  }
  g_orig.vs_set_samplers(self, start_slot, num_samplers, samplers);
}

inline void STDMETHODCALLTYPE Hook_OMSetRenderTargets(ID3D11DeviceContext* self, UINT num_views,
                                                       ID3D11RenderTargetView* const* rtvs,
                                                       ID3D11DepthStencilView* dsv) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)) {
    falcom_opt::shadow_timeslice::OnNativeBindDsv(dsv);
  }
  if (!IsFilterActive(self)) return g_orig.om_set_render_targets(self, num_views, rtvs, dsv);
  g_shadow.vs_srv_mask = 0u;
  g_shadow.ps_srv_mask = 0u;
  g_shadow.cs_srv_mask = 0u;
  g_orig.om_set_render_targets(self, num_views, rtvs, dsv);
}

inline void STDMETHODCALLTYPE Hook_OMSetRenderTargetsAndUnorderedAccessViews(
    ID3D11DeviceContext* self, UINT num_rtvs, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv,
    UINT uav_start_slot, UINT num_uavs, ID3D11UnorderedAccessView* const* uavs, const UINT* uav_initial_counts) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)) {
    falcom_opt::shadow_timeslice::OnNativeBindDsv(dsv);
  }
  if (!IsFilterActive(self)) {
    return g_orig.om_set_render_targets_and_unordered_access_views(self, num_rtvs, rtvs, dsv, uav_start_slot,
                                                                   num_uavs, uavs, uav_initial_counts);
  }
  g_shadow.vs_srv_mask = 0u;
  g_shadow.ps_srv_mask = 0u;
  g_shadow.cs_srv_mask = 0u;
  g_orig.om_set_render_targets_and_unordered_access_views(self, num_rtvs, rtvs, dsv, uav_start_slot, num_uavs, uavs,
                                                           uav_initial_counts);
}

inline void STDMETHODCALLTYPE Hook_OMSetBlendState(ID3D11DeviceContext* self, ID3D11BlendState* blend_state,
                                                    const FLOAT* blend_factor, UINT sample_mask) {
  if (!IsFilterActive(self)) return g_orig.om_set_blend_state(self, blend_state, blend_factor, sample_mask);
  g_stats.frame.state_total += 1u;
  float normalized_factor[4] = {1.f, 1.f, 1.f, 1.f};
  if (blend_factor != nullptr) std::memcpy(normalized_factor, blend_factor, sizeof(normalized_factor));
  if (g_shadow.blend_valid && g_shadow.blend_state == blend_state && g_shadow.sample_mask == sample_mask
      && std::memcmp(g_shadow.blend_factor.data(), normalized_factor, sizeof(normalized_factor)) == 0) {
    g_stats.frame.state_elided += 1u;
    return;
  }
  g_shadow.blend_state = blend_state;
  std::memcpy(g_shadow.blend_factor.data(), normalized_factor, sizeof(normalized_factor));
  g_shadow.sample_mask = sample_mask;
  g_shadow.blend_valid = true;
  g_orig.om_set_blend_state(self, blend_state, blend_factor, sample_mask);
}

inline void STDMETHODCALLTYPE Hook_OMSetDepthStencilState(ID3D11DeviceContext* self,
                                                           ID3D11DepthStencilState* depth_stencil_state,
                                                           UINT stencil_ref) {
  if (!IsFilterActive(self)) return g_orig.om_set_depth_stencil_state(self, depth_stencil_state, stencil_ref);
  g_stats.frame.state_total += 1u;
  if (g_shadow.dss_valid && g_shadow.dss == depth_stencil_state && g_shadow.stencil_ref == stencil_ref) {
    g_stats.frame.state_elided += 1u;
    return;
  }
  g_shadow.dss = depth_stencil_state;
  g_shadow.stencil_ref = stencil_ref;
  g_shadow.dss_valid = true;
  g_orig.om_set_depth_stencil_state(self, depth_stencil_state, stencil_ref);
}

inline void STDMETHODCALLTYPE Hook_RSSetState(ID3D11DeviceContext* self, ID3D11RasterizerState* rasterizer_state) {
  if (!IsFilterActive(self)) return g_orig.rs_set_state(self, rasterizer_state);
  g_stats.frame.state_total += 1u;
  if (g_shadow.rs_valid && g_shadow.rs == rasterizer_state) {
    g_stats.frame.state_elided += 1u;
    return;
  }
  g_shadow.rs = rasterizer_state;
  g_shadow.rs_valid = true;
  g_orig.rs_set_state(self, rasterizer_state);
}

inline void STDMETHODCALLTYPE Hook_CopySubresourceRegion(ID3D11DeviceContext* self, ID3D11Resource* dst_resource,
                                                          UINT dst_subresource, UINT dst_x, UINT dst_y, UINT dst_z,
                                                          ID3D11Resource* src_resource, UINT src_subresource,
                                                          const D3D11_BOX* src_box) {
  if (!IsFilterActive(self)) {
    return g_orig.copy_subresource_region(self, dst_resource, dst_subresource, dst_x, dst_y, dst_z, src_resource,
                                          src_subresource, src_box);
  }
  InvalidateCbEntry(dst_resource);
  g_orig.copy_subresource_region(self, dst_resource, dst_subresource, dst_x, dst_y, dst_z, src_resource,
                                 src_subresource, src_box);
}

inline void STDMETHODCALLTYPE Hook_CopyResource(ID3D11DeviceContext* self, ID3D11Resource* dst_resource,
                                                 ID3D11Resource* src_resource) {
  if (!IsFilterActive(self)) return g_orig.copy_resource(self, dst_resource, src_resource);
  InvalidateCbEntry(dst_resource);
  g_orig.copy_resource(self, dst_resource, src_resource);
}

inline void STDMETHODCALLTYPE Hook_UpdateSubresource(ID3D11DeviceContext* self, ID3D11Resource* dst_resource,
                                                      UINT dst_subresource, const D3D11_BOX* dst_box,
                                                      const void* src_data, UINT src_row_pitch,
                                                      UINT src_depth_pitch) {
  const bool filter_active = IsFilterActive(self);
  if (!filter_active) {
    const void* effective_src = src_data;
    if (falcom_opt::shadow_timeslice::IsActive() && dst_resource != nullptr && src_data != nullptr
        && dst_subresource == 0u && dst_box == nullptr
        && self == g_immediate_ctx.load(std::memory_order_relaxed)) {
      effective_src = falcom_opt::shadow_timeslice::MaybePatchSceneCb(dst_resource, 0u, src_data);
    }
    g_orig.update_subresource(self, dst_resource, dst_subresource, dst_box, effective_src, src_row_pitch,
                              src_depth_pitch);
    return;
  }
  if (g_has_destroyed.load(std::memory_order_acquire)) DrainDestroyedCbs();
  if (dst_resource == nullptr || src_data == nullptr || dst_subresource != 0u || dst_box != nullptr) {
    InvalidateCbEntry(dst_resource);
    return g_orig.update_subresource(self, dst_resource, dst_subresource, dst_box, src_data, src_row_pitch,
                                     src_depth_pitch);
  }
  bool inserted = false;
  CbShadowEntry* found = FindOrInsertCbEntry(dst_resource, &inserted);
  if (found == nullptr) {
    return g_orig.update_subresource(self, dst_resource, dst_subresource, dst_box, src_data, src_row_pitch,
                                     src_depth_pitch);
  }
  if (inserted) {
    D3D11_RESOURCE_DIMENSION type = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    dst_resource->GetType(&type);
    if (type == D3D11_RESOURCE_DIMENSION_BUFFER) {
      D3D11_BUFFER_DESC desc = {};
      static_cast<ID3D11Buffer*>(dst_resource)->GetDesc(&desc);
      if ((desc.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0u && desc.ByteWidth > 0u && desc.ByteWidth <= 16384u) {
        found->is_cb = true;
        found->byte_width = desc.ByteWidth;
        found->bytes.resize(desc.ByteWidth);
      }
    }
  }
  CbShadowEntry& entry = *found;
  if (!entry.is_cb) {
    return g_orig.update_subresource(self, dst_resource, dst_subresource, dst_box, src_data, src_row_pitch,
                                     src_depth_pitch);
  }
  const void* effective_src = src_data;
  if (falcom_opt::shadow_timeslice::IsActive()
      && self == g_immediate_ctx.load(std::memory_order_relaxed)) {
    effective_src = falcom_opt::shadow_timeslice::MaybePatchSceneCb(dst_resource, entry.byte_width, src_data);
  }
  g_stats.frame.cb_upd_total += 1u;
  if (entry.valid && std::memcmp(entry.bytes.data(), effective_src, entry.byte_width) == 0) {
    g_stats.frame.cb_upd_elided += 1u;
    return;
  }
  std::memcpy(entry.bytes.data(), effective_src, entry.byte_width);
  entry.valid = true;
  g_orig.update_subresource(self, dst_resource, dst_subresource, dst_box, effective_src, src_row_pitch,
                            src_depth_pitch);
}

inline void STDMETHODCALLTYPE Hook_ExecuteCommandList(ID3D11DeviceContext* self, ID3D11CommandList* command_list,
                                                       BOOL restore_context_state) {
  if (!IsFilterActive(self)) return g_orig.execute_command_list(self, command_list, restore_context_state);
  ClearCbCache();
  if (restore_context_state == FALSE) {
    g_shadow.Reset();
  }
  g_orig.execute_command_list(self, command_list, restore_context_state);
}

inline void STDMETHODCALLTYPE Hook_CSSetShaderResources(ID3D11DeviceContext* self, UINT start_slot, UINT num_views,
                                                         ID3D11ShaderResourceView* const* views) {
  if (!IsFilterActive(self)) return g_orig.cs_set_shader_resources(self, start_slot, num_views, views);
  g_stats.frame.srv_total += 1u;
  if (TryElideBindingRange(&g_shadow.cs_srvs, &g_shadow.cs_srv_mask, start_slot, num_views, views)) {
    g_stats.frame.srv_elided += 1u;
    return;
  }
  g_orig.cs_set_shader_resources(self, start_slot, num_views, views);
}

inline void STDMETHODCALLTYPE Hook_CSSetUnorderedAccessViews(ID3D11DeviceContext* self, UINT start_slot,
                                                              UINT num_uavs,
                                                              ID3D11UnorderedAccessView* const* uavs,
                                                              const UINT* uav_initial_counts) {
  if (!IsFilterActive(self)) {
    return g_orig.cs_set_unordered_access_views(self, start_slot, num_uavs, uavs, uav_initial_counts);
  }
  g_shadow.vs_srv_mask = 0u;
  g_shadow.ps_srv_mask = 0u;
  g_shadow.cs_srv_mask = 0u;
  g_orig.cs_set_unordered_access_views(self, start_slot, num_uavs, uavs, uav_initial_counts);
}

inline void STDMETHODCALLTYPE Hook_CSSetShader(ID3D11DeviceContext* self, ID3D11ComputeShader* shader,
                                                ID3D11ClassInstance* const* class_instances,
                                                UINT num_class_instances) {
  if (!IsFilterActive(self)) return g_orig.cs_set_shader(self, shader, class_instances, num_class_instances);
  g_stats.frame.shader_total += 1u;
  if (num_class_instances != 0u || class_instances != nullptr) {
    g_shadow.cs_valid = false;
    return g_orig.cs_set_shader(self, shader, class_instances, num_class_instances);
  }
  if (g_shadow.cs_valid && g_shadow.cs == shader) {
    g_stats.frame.shader_elided += 1u;
    return;
  }
  g_shadow.cs = shader;
  g_shadow.cs_valid = true;
  g_orig.cs_set_shader(self, shader, class_instances, num_class_instances);
}

inline void STDMETHODCALLTYPE Hook_CSSetSamplers(ID3D11DeviceContext* self, UINT start_slot, UINT num_samplers,
                                                  ID3D11SamplerState* const* samplers) {
  if (!IsFilterActive(self)) return g_orig.cs_set_samplers(self, start_slot, num_samplers, samplers);
  g_stats.frame.smp_total += 1u;
  if (TryElideBindingRange(&g_shadow.cs_samplers, &g_shadow.cs_smp_mask, start_slot, num_samplers, samplers)) {
    g_stats.frame.smp_elided += 1u;
    return;
  }
  g_orig.cs_set_samplers(self, start_slot, num_samplers, samplers);
}

inline void STDMETHODCALLTYPE Hook_CSSetConstantBuffers(ID3D11DeviceContext* self, UINT start_slot,
                                                         UINT num_buffers, ID3D11Buffer* const* buffers) {
  if (!IsFilterActive(self)) return g_orig.cs_set_constant_buffers(self, start_slot, num_buffers, buffers);
  g_stats.frame.cbv_total += 1u;
  if (TryElideBindingRange(&g_shadow.cs_cbs, &g_shadow.cs_cb_mask, start_slot, num_buffers, buffers)) {
    g_stats.frame.cbv_elided += 1u;
    return;
  }
  g_orig.cs_set_constant_buffers(self, start_slot, num_buffers, buffers);
}

inline void STDMETHODCALLTYPE Hook_ClearState(ID3D11DeviceContext* self) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)) {
    falcom_opt::shadow_timeslice::OnNativeBindDsv(nullptr);
  }
  if (!IsFilterActive(self)) return g_orig.clear_state(self);
  g_shadow.Reset();
  g_orig.clear_state(self);
}

inline void STDMETHODCALLTYPE Hook_DrawIndexed(ID3D11DeviceContext* self, UINT index_count,
                                                UINT start_index_location, INT base_vertex_location) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::ShouldSkipCurrentDraw()) {
    return;
  }
  g_orig.draw_indexed(self, index_count, start_index_location, base_vertex_location);
}

inline void STDMETHODCALLTYPE Hook_Draw(ID3D11DeviceContext* self, UINT vertex_count,
                                        UINT start_vertex_location) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::ShouldSkipCurrentDraw()) {
    return;
  }
  g_orig.draw(self, vertex_count, start_vertex_location);
}

inline void STDMETHODCALLTYPE Hook_DrawIndexedInstanced(ID3D11DeviceContext* self, UINT index_count_per_instance,
                                                         UINT instance_count, UINT start_index_location,
                                                         INT base_vertex_location, UINT start_instance_location) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::ShouldSkipCurrentDraw()) {
    return;
  }
  g_orig.draw_indexed_instanced(self, index_count_per_instance, instance_count, start_index_location,
                                base_vertex_location, start_instance_location);
}

inline void STDMETHODCALLTYPE Hook_DrawInstanced(ID3D11DeviceContext* self, UINT vertex_count_per_instance,
                                                  UINT instance_count, UINT start_vertex_location,
                                                  UINT start_instance_location) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::ShouldSkipCurrentDraw()) {
    return;
  }
  g_orig.draw_instanced(self, vertex_count_per_instance, instance_count, start_vertex_location,
                        start_instance_location);
}

inline void STDMETHODCALLTYPE Hook_DrawIndexedInstancedIndirect(ID3D11DeviceContext* self, ID3D11Buffer* buffer,
                                                                UINT offset) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::ShouldSkipCurrentDraw()) {
    return;
  }
  g_orig.draw_indexed_instanced_indirect(self, buffer, offset);
}

inline void STDMETHODCALLTYPE Hook_DrawInstancedIndirect(ID3D11DeviceContext* self, ID3D11Buffer* buffer,
                                                          UINT offset) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::ShouldSkipCurrentDraw()) {
    return;
  }
  g_orig.draw_instanced_indirect(self, buffer, offset);
}

inline void STDMETHODCALLTYPE Hook_ClearDepthStencilView(ID3D11DeviceContext* self, ID3D11DepthStencilView* dsv,
                                                          UINT clear_flags, FLOAT depth, UINT8 stencil) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::OnNativeClearDsv(self, dsv, clear_flags, depth, stencil,
                                                        g_orig.clear_depth_stencil_view)) {
    return;
  }
  g_orig.clear_depth_stencil_view(self, dsv, clear_flags, depth, stencil);
}

inline HRESULT STDMETHODCALLTYPE Hook_Map(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT subresource,
                                          D3D11_MAP map_type, UINT map_flags,
                                          D3D11_MAPPED_SUBRESOURCE* mapped_resource) {
  const bool filter_active = IsFilterActive(self);
  if (filter_active) {
    InvalidateCbEntry(resource);
  }
  const HRESULT result = g_orig.map(self, resource, subresource, map_type, map_flags, mapped_resource);
  if (SUCCEEDED(result) && mapped_resource != nullptr && mapped_resource->pData != nullptr && resource != nullptr
      && subresource == 0u && map_type == D3D11_MAP_WRITE_DISCARD
      && self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::IsSceneCbCandidate(resource)) {
    void* staging = falcom_opt::shadow_timeslice::BeginDynamicSceneCbMap(resource, subresource, mapped_resource);
    if (staging != nullptr) {
      mapped_resource->pData = staging;
    }
  }
  return result;
}

inline void STDMETHODCALLTYPE Hook_Unmap(ID3D11DeviceContext* self, ID3D11Resource* resource, UINT subresource) {
  if (self == g_immediate_ctx.load(std::memory_order_relaxed)
      && falcom_opt::shadow_timeslice::HasPendingDynamicMap(resource, subresource)) {
    falcom_opt::shadow_timeslice::FinishDynamicSceneCbMap(resource, subresource);
  }
  g_orig.unmap(self, resource, subresource);
}

inline bool TryReadCachedCb(ID3D11Buffer* buffer, void* out, std::size_t max_bytes, uint32_t* out_size) {
  if (buffer == nullptr || out == nullptr) return false;
  const CbShadowEntry* entry = FindCbEntry(buffer);
  if (entry == nullptr || !entry->is_cb || !entry->valid) return false;
  if (entry->byte_width > max_bytes) return false;
  std::memcpy(out, entry->bytes.data(), entry->byte_width);
  if (out_size != nullptr) *out_size = entry->byte_width;
  return true;
}

inline void InstallHooksForContext(ID3D11DeviceContext* context) {
  if (g_hooks_installed.load(std::memory_order_acquire) || context == nullptr) return;
  const std::unique_lock lock(g_install_mutex);
  if (g_hooks_installed.load(std::memory_order_relaxed)) return;
  void** vtable = *reinterpret_cast<void***>(context);
  if (vtable == nullptr) return;
  const MH_STATUS init_status = MH_Initialize();
  if (init_status != MH_OK && init_status != MH_ERROR_ALREADY_INITIALIZED) return;
  struct HookSpec {
    uint32_t slot = 0u;
    void* hook = nullptr;
    void** original = nullptr;
  };
  const HookSpec hook_specs[] = {
      {.slot = 7u,
       .hook = reinterpret_cast<void*>(&Hook_VSSetConstantBuffers),
       .original = reinterpret_cast<void**>(&g_orig.vs_set_constant_buffers)},
      {.slot = 8u,
       .hook = reinterpret_cast<void*>(&Hook_PSSetShaderResources),
       .original = reinterpret_cast<void**>(&g_orig.ps_set_shader_resources)},
      {.slot = 9u,
       .hook = reinterpret_cast<void*>(&Hook_PSSetShader),
       .original = reinterpret_cast<void**>(&g_orig.ps_set_shader)},
      {.slot = 10u,
       .hook = reinterpret_cast<void*>(&Hook_PSSetSamplers),
       .original = reinterpret_cast<void**>(&g_orig.ps_set_samplers)},
      {.slot = 11u,
       .hook = reinterpret_cast<void*>(&Hook_VSSetShader),
       .original = reinterpret_cast<void**>(&g_orig.vs_set_shader)},
      {.slot = 12u,
       .hook = reinterpret_cast<void*>(&Hook_DrawIndexed),
       .original = reinterpret_cast<void**>(&g_orig.draw_indexed)},
      {.slot = 13u,
       .hook = reinterpret_cast<void*>(&Hook_Draw),
       .original = reinterpret_cast<void**>(&g_orig.draw)},
      {.slot = 14u,
       .hook = reinterpret_cast<void*>(&Hook_Map),
       .original = reinterpret_cast<void**>(&g_orig.map)},
      {.slot = 15u,
       .hook = reinterpret_cast<void*>(&Hook_Unmap),
       .original = reinterpret_cast<void**>(&g_orig.unmap)},
      {.slot = 16u,
       .hook = reinterpret_cast<void*>(&Hook_PSSetConstantBuffers),
       .original = reinterpret_cast<void**>(&g_orig.ps_set_constant_buffers)},
      {.slot = 17u,
       .hook = reinterpret_cast<void*>(&Hook_IASetInputLayout),
       .original = reinterpret_cast<void**>(&g_orig.ia_set_input_layout)},
      {.slot = 18u,
       .hook = reinterpret_cast<void*>(&Hook_IASetVertexBuffers),
       .original = reinterpret_cast<void**>(&g_orig.ia_set_vertex_buffers)},
      {.slot = 19u,
       .hook = reinterpret_cast<void*>(&Hook_IASetIndexBuffer),
       .original = reinterpret_cast<void**>(&g_orig.ia_set_index_buffer)},
      {.slot = 20u,
       .hook = reinterpret_cast<void*>(&Hook_DrawIndexedInstanced),
       .original = reinterpret_cast<void**>(&g_orig.draw_indexed_instanced)},
      {.slot = 21u,
       .hook = reinterpret_cast<void*>(&Hook_DrawInstanced),
       .original = reinterpret_cast<void**>(&g_orig.draw_instanced)},
      {.slot = 24u,
       .hook = reinterpret_cast<void*>(&Hook_IASetPrimitiveTopology),
       .original = reinterpret_cast<void**>(&g_orig.ia_set_primitive_topology)},
      {.slot = 25u,
       .hook = reinterpret_cast<void*>(&Hook_VSSetShaderResources),
       .original = reinterpret_cast<void**>(&g_orig.vs_set_shader_resources)},
      {.slot = 26u,
       .hook = reinterpret_cast<void*>(&Hook_VSSetSamplers),
       .original = reinterpret_cast<void**>(&g_orig.vs_set_samplers)},
      {.slot = 33u,
       .hook = reinterpret_cast<void*>(&Hook_OMSetRenderTargets),
       .original = reinterpret_cast<void**>(&g_orig.om_set_render_targets)},
      {.slot = 34u,
       .hook = reinterpret_cast<void*>(&Hook_OMSetRenderTargetsAndUnorderedAccessViews),
       .original = reinterpret_cast<void**>(&g_orig.om_set_render_targets_and_unordered_access_views)},
      {.slot = 35u,
       .hook = reinterpret_cast<void*>(&Hook_OMSetBlendState),
       .original = reinterpret_cast<void**>(&g_orig.om_set_blend_state)},
      {.slot = 36u,
       .hook = reinterpret_cast<void*>(&Hook_OMSetDepthStencilState),
       .original = reinterpret_cast<void**>(&g_orig.om_set_depth_stencil_state)},
      {.slot = 39u,
       .hook = reinterpret_cast<void*>(&Hook_DrawIndexedInstancedIndirect),
       .original = reinterpret_cast<void**>(&g_orig.draw_indexed_instanced_indirect)},
      {.slot = 40u,
       .hook = reinterpret_cast<void*>(&Hook_DrawInstancedIndirect),
       .original = reinterpret_cast<void**>(&g_orig.draw_instanced_indirect)},
      {.slot = 43u,
       .hook = reinterpret_cast<void*>(&Hook_RSSetState),
       .original = reinterpret_cast<void**>(&g_orig.rs_set_state)},
      {.slot = 46u,
       .hook = reinterpret_cast<void*>(&Hook_CopySubresourceRegion),
       .original = reinterpret_cast<void**>(&g_orig.copy_subresource_region)},
      {.slot = 47u,
       .hook = reinterpret_cast<void*>(&Hook_CopyResource),
       .original = reinterpret_cast<void**>(&g_orig.copy_resource)},
      {.slot = 48u,
       .hook = reinterpret_cast<void*>(&Hook_UpdateSubresource),
       .original = reinterpret_cast<void**>(&g_orig.update_subresource)},
      {.slot = 53u,
       .hook = reinterpret_cast<void*>(&Hook_ClearDepthStencilView),
       .original = reinterpret_cast<void**>(&g_orig.clear_depth_stencil_view)},
      {.slot = 58u,
       .hook = reinterpret_cast<void*>(&Hook_ExecuteCommandList),
       .original = reinterpret_cast<void**>(&g_orig.execute_command_list)},
      {.slot = 67u,
       .hook = reinterpret_cast<void*>(&Hook_CSSetShaderResources),
       .original = reinterpret_cast<void**>(&g_orig.cs_set_shader_resources)},
      {.slot = 68u,
       .hook = reinterpret_cast<void*>(&Hook_CSSetUnorderedAccessViews),
       .original = reinterpret_cast<void**>(&g_orig.cs_set_unordered_access_views)},
      {.slot = 69u,
       .hook = reinterpret_cast<void*>(&Hook_CSSetShader),
       .original = reinterpret_cast<void**>(&g_orig.cs_set_shader)},
      {.slot = 70u,
       .hook = reinterpret_cast<void*>(&Hook_CSSetSamplers),
       .original = reinterpret_cast<void**>(&g_orig.cs_set_samplers)},
      {.slot = 71u,
       .hook = reinterpret_cast<void*>(&Hook_CSSetConstantBuffers),
       .original = reinterpret_cast<void**>(&g_orig.cs_set_constant_buffers)},
      {.slot = 110u,
       .hook = reinterpret_cast<void*>(&Hook_ClearState),
       .original = reinterpret_cast<void**>(&g_orig.clear_state)},
  };
  g_hooked_targets.clear();
  for (const HookSpec& spec : hook_specs) {
    void* target = vtable[spec.slot];
    if (target == nullptr) continue;
    if (MH_CreateHook(target, spec.hook, spec.original) != MH_OK) continue;
    g_hooked_targets.push_back(target);
    MH_QueueEnableHook(target);
  }
  MH_ApplyQueued();
  g_installed_hook_count.store(static_cast<uint32_t>(g_hooked_targets.size()), std::memory_order_relaxed);
  g_draw_vtable.store(vtable, std::memory_order_relaxed);
  g_draw_ctx.store(context, std::memory_order_relaxed);
  g_draw_ctx_type.store(static_cast<int32_t>(context->GetType()), std::memory_order_relaxed);
  g_immediate_ctx.store(context, std::memory_order_release);
  g_seen_shadow_generation = g_shadow_generation.load(std::memory_order_acquire);
  g_shadow.Reset();
  ClearCbCache();
  g_hooks_installed.store(true, std::memory_order_release);
}

inline void UninstallHooks() {
  const std::unique_lock lock(g_install_mutex);
  if (!g_hooked_targets.empty()) {
    for (void* target : g_hooked_targets) {
      MH_QueueDisableHook(target);
    }
    MH_ApplyQueued();
    for (void* target : g_hooked_targets) {
      MH_RemoveHook(target);
    }
    g_hooked_targets.clear();
  }
  // MinHook is process-wide and may be shared with other addon utilities; never call MH_Uninitialize here.
  g_orig = OrigVtable{};
  g_immediate_ctx.store(nullptr, std::memory_order_release);
  g_present_vtable.store(nullptr, std::memory_order_relaxed);
  g_present_ctx.store(nullptr, std::memory_order_relaxed);
  g_draw_vtable.store(nullptr, std::memory_order_relaxed);
  g_draw_ctx.store(nullptr, std::memory_order_relaxed);
  g_draw_ctx_type.store(-1, std::memory_order_relaxed);
  g_deferred_skipped.store(0u, std::memory_order_relaxed);
  g_hooks_installed.store(false, std::memory_order_release);
  g_installed_hook_count.store(0u, std::memory_order_relaxed);
  g_shadow.Reset();
  ClearCbCache();
  {
    const std::unique_lock destroy_lock(g_destroy_mutex);
    g_destroyed_queue.clear();
    g_has_destroyed.store(false, std::memory_order_relaxed);
  }
}

inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11 || resource.handle == 0u) return;
  falcom_opt::shadow_timeslice::OnDestroyResource(device, resource);
  if (!g_hooks_installed.load(std::memory_order_relaxed)) return;
  const std::unique_lock lock(g_destroy_mutex);
  g_destroyed_queue.push_back(
      reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(resource.handle)));  // NOLINT(performance-no-int-to-ptr)
  g_has_destroyed.store(true, std::memory_order_release);
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  UninstallHooks();
  g_stats = FilterStats{};
}

inline void OnDetach() {
  UninstallHooks();
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t, uint32_t) {
  if (g_hooks_installed.load(std::memory_order_acquire) || cmd_list == nullptr) return false;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return false;
  InstallHooksForContext(reinterpret_cast<ID3D11DeviceContext*>(
      static_cast<uintptr_t>(cmd_list->get_native())));  // NOLINT(performance-no-int-to-ptr)
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  if (g_hooks_installed.load(std::memory_order_acquire) || cmd_list == nullptr) return false;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return false;
  InstallHooksForContext(reinterpret_cast<ID3D11DeviceContext*>(
      static_cast<uintptr_t>(cmd_list->get_native())));  // NOLINT(performance-no-int-to-ptr)
  return false;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  SyncEnabled();
  if (g_has_destroyed.load(std::memory_order_acquire)) DrainDestroyedCbs();
  if (g_present_vtable.load(std::memory_order_relaxed) == nullptr && queue != nullptr) {
    auto* device = queue->get_device();
    if (device != nullptr && device->get_api() == reshade::api::device_api::d3d11) {
      auto* immediate = queue->get_immediate_command_list();
      if (immediate != nullptr) {
        auto* context = reinterpret_cast<ID3D11DeviceContext*>(
            static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
        if (context != nullptr) {
          void** vtable = *reinterpret_cast<void***>(context);
          if (vtable != nullptr) {
            g_present_ctx.store(context, std::memory_order_relaxed);
            g_present_vtable.store(vtable, std::memory_order_relaxed);
          }
        }
      }
    }
  }
  const uint64_t generation = g_shadow_generation.load(std::memory_order_acquire);
  if (g_seen_shadow_generation != generation) {
    g_seen_shadow_generation = generation;
    ClearCbCache();
  }
  g_shadow.Reset();
  g_stats.last_frame = g_stats.frame;
  g_stats.total.shader_elided += g_stats.frame.shader_elided;
  g_stats.total.shader_total += g_stats.frame.shader_total;
  g_stats.total.state_elided += g_stats.frame.state_elided;
  g_stats.total.state_total += g_stats.frame.state_total;
  g_stats.total.srv_elided += g_stats.frame.srv_elided;
  g_stats.total.srv_total += g_stats.frame.srv_total;
  g_stats.total.cbv_elided += g_stats.frame.cbv_elided;
  g_stats.total.cbv_total += g_stats.frame.cbv_total;
  g_stats.total.smp_elided += g_stats.frame.smp_elided;
  g_stats.total.smp_total += g_stats.frame.smp_total;
  g_stats.total.ia_elided += g_stats.frame.ia_elided;
  g_stats.total.ia_total += g_stats.frame.ia_total;
  g_stats.total.cb_upd_elided += g_stats.frame.cb_upd_elided;
  g_stats.total.cb_upd_total += g_stats.frame.cb_upd_total;
  const FilterCounters last = g_stats.last_frame;
  const FilterCounters total = g_stats.total;
  g_stats.frame = FilterCounters{};
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  const uint64_t binds_elided_total = total.shader_elided + total.state_elided + total.srv_elided + total.cbv_elided
                                      + total.smp_elided + total.ia_elided;
  const void* present_vtable = g_present_vtable.load(std::memory_order_relaxed);
  const void* draw_vtable = g_draw_vtable.load(std::memory_order_relaxed);
  const char* draw_vtable_diff = "unseen";
  if (draw_vtable != nullptr && present_vtable != nullptr) {
    draw_vtable_diff = (draw_vtable != present_vtable ? "yes" : "no");
  }
  const int32_t draw_ctx_type = g_draw_ctx_type.load(std::memory_order_relaxed);
  const char* draw_ctx = "unseen";
  if (draw_ctx_type == static_cast<int32_t>(D3D11_DEVICE_CONTEXT_IMMEDIATE)) {
    draw_ctx = "imm";
  } else if (draw_ctx_type == static_cast<int32_t>(D3D11_DEVICE_CONTEXT_DEFERRED)) {
    draw_ctx = "def";
  }
  const void* present_ctx = g_present_ctx.load(std::memory_order_relaxed);
  const void* draw_ctx_ptr = g_draw_ctx.load(std::memory_order_relaxed);
  const char* ctx_same = "unseen";
  if (draw_ctx_ptr != nullptr && present_ctx != nullptr) {
    ctx_same = (draw_ctx_ptr == present_ctx ? "yes" : "no");
  }
  const std::string section = std::format(
      "[vtable_filter]\n"
      "vtable_filter: {} | hooks={}({}/36) | rebound={} | draw_vtable_diff={} | draw_ctx={} | ctx_same={} | "
      "deferred_skipped={} | last_frame: shader={}/{} state={}/{} srv={}/{} cbv={}/{} "
      "smp={}/{} ia={}/{} cb_upd={}/{} | total_elided: binds={} cb_upd={}",
      (g_enabled.load(std::memory_order_relaxed) ? "on" : "off"),
      (g_hooks_installed.load(std::memory_order_relaxed) ? "installed" : "uninstalled"),
      g_installed_hook_count.load(std::memory_order_relaxed), g_ctx_rebound_count.load(std::memory_order_relaxed),
      draw_vtable_diff, draw_ctx, ctx_same, g_deferred_skipped.load(std::memory_order_relaxed),
      last.shader_elided, last.shader_total, last.state_elided, last.state_total, last.srv_elided, last.srv_total,
      last.cbv_elided, last.cbv_total, last.smp_elided, last.smp_total, last.ia_elided, last.ia_total,
      last.cb_upd_elided, last.cb_upd_total, binds_elided_total, total.cb_upd_elided);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.vtable_filter_section = section;
}

}  // namespace falcom_opt::vtable_filter
