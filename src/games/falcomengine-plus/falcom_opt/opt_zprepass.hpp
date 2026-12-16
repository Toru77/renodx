#pragma once

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/pipeline.hpp"
#include "../world/contract/dxbc_reflect.hpp"
#include "../world/contract/shader_contract.hpp"
#include "./opt_report.hpp"
#include "./opt_state_cache.hpp"

namespace falcom_opt::zprepass {

inline constexpr uint32_t MAX_BATCH = 1024u;
inline constexpr uint32_t MAX_VIEWPORTS = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
inline constexpr uint32_t MAX_CB_SIZE = 65536u;
inline constexpr uint32_t CB_RING_SIZE = 4u * 1024u * 1024u;
inline constexpr uint32_t CB_RING_ALIGN = 256u;
inline constexpr uint32_t CB_SLOT_COUNT = 8u;

inline float g_enabled_setting = 1.f;
inline std::atomic<bool> g_enabled{true};
inline thread_local bool g_in_zprepass = false;

inline void SyncEnabled() {
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
}

enum class DrawKind : uint8_t {
  DRAW_INDEXED = 0u,
  DRAW_INDEXED_INDIRECT = 1u,
};

struct DrawState {
  ID3D11VertexShader* vs = nullptr;
  ID3D11PixelShader* ps = nullptr;
  ID3D11InputLayout* il = nullptr;
  D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ID3D11Buffer* vbs[4] = {};
  UINT vb_strides[4] = {};
  UINT vb_offsets[4] = {};
  ID3D11Buffer* ib = nullptr;
  DXGI_FORMAT ib_fmt = DXGI_FORMAT_UNKNOWN;
  UINT ib_offset = 0u;
  ID3D11Buffer* vs_cbs[CB_SLOT_COUNT] = {};
  UINT vs_cb_first[CB_SLOT_COUNT] = {};
  UINT vs_cb_num[CB_SLOT_COUNT] = {};
  bool vs_cb_from_ring[CB_SLOT_COUNT] = {};
  UINT vs_cb_ring_first[CB_SLOT_COUNT] = {};
  UINT vs_cb_ring_num[CB_SLOT_COUNT] = {};
  ID3D11Buffer* ps_cbs[CB_SLOT_COUNT] = {};
  UINT ps_cb_first[CB_SLOT_COUNT] = {};
  UINT ps_cb_num[CB_SLOT_COUNT] = {};
  bool ps_cb_from_ring[CB_SLOT_COUNT] = {};
  UINT ps_cb_ring_first[CB_SLOT_COUNT] = {};
  UINT ps_cb_ring_num[CB_SLOT_COUNT] = {};
  ID3D11ShaderResourceView* vs_srvs[8] = {};
  ID3D11ShaderResourceView* ps_srvs[16] = {};
  ID3D11SamplerState* ps_samplers[16] = {};
  ID3D11RasterizerState* rs = nullptr;
  ID3D11BlendState* bs = nullptr;
  float blend_factor[4] = {};
  UINT sample_mask = 0u;
  ID3D11DepthStencilState* orig_dss = nullptr;
  UINT stencil_ref = 0u;
};

struct PendingDraw {
  DrawKind kind = DrawKind::DRAW_INDEXED;
  uint32_t index_count = 0u;
  uint32_t instance_count = 0u;
  uint32_t first_index = 0u;
  int32_t vertex_offset = 0;
  uint32_t first_instance = 0u;
  ID3D11Buffer* args_buf = nullptr;
  UINT args_offset = 0u;
  DrawState state;
};

struct ActivePipeline {
  bool ps_classified = false;
  bool hs_active = false;
  bool ds_active = false;
  bool gs_active = false;
};

struct BufferMeta {
  uint32_t byte_width = 0u;
  uint32_t bind_flags = 0u;
  D3D11_USAGE usage = D3D11_USAGE_DEFAULT;
  bool ever_cpu_written = false;
};

struct PendingCbMap {
  const void* data = nullptr;
  uint64_t offset = 0u;
  uint64_t size = 0u;
  uint64_t buffer_size = 0u;
};

struct Counters {
  uint64_t batched = 0u;
  uint64_t flushes = 0u;
  uint64_t skipped = 0u;
  uint64_t max_ring_bytes = 0u;
};

struct State {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, bool> classified;
  std::unordered_map<uint64_t, ActivePipeline> active;
  std::unordered_map<ID3D11DepthStencilState*, ID3D11DepthStencilState*> equal_dss;
  std::unordered_map<uint64_t, BufferMeta> buffer_meta;
  std::unordered_map<uint64_t, std::vector<uint8_t>> cb_shadow;
  std::unordered_map<uint64_t, PendingCbMap> pending_cb_maps;
  std::unordered_map<ID3D11DeviceContext*, ID3D11DeviceContext1*> context1;
  std::vector<PendingDraw> pending;
  std::vector<uint8_t> ring_staging;
  ID3D11Buffer* cb_ring = nullptr;
  bool cb_ring_failed = false;
  bool depth_only_batch = false;
  ID3D11DeviceContext* batch_context = nullptr;
  ID3D11RenderTargetView* batch_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* batch_dsv = nullptr;
  D3D11_VIEWPORT batch_viewports[MAX_VIEWPORTS] = {};
  UINT batch_viewport_count = 0u;
  Counters frame;
  Counters last_frame;
  uint64_t total_batched = 0u;
};

inline State g_state;
inline std::atomic<bool> g_has_pending{false};

inline BufferMeta ResolveBufferMeta(uint64_t key, ID3D11Buffer* buffer) {
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.buffer_meta.find(key); it != g_state.buffer_meta.end()) {
      return it->second;
    }
  }
  BufferMeta meta{};
  if (buffer != nullptr) {
    D3D11_BUFFER_DESC desc = {};
    buffer->GetDesc(&desc);
    meta.byte_width = desc.ByteWidth;
    meta.bind_flags = desc.BindFlags;
    meta.usage = desc.Usage;
  }
  const std::unique_lock lock(g_state.mutex);
  const auto [it, inserted] = g_state.buffer_meta.emplace(key, meta);
  (void)inserted;
  return it->second;
}

inline bool IsDynamicNonCbBuffer(uint64_t key, ID3D11Buffer* buffer) {
  const BufferMeta meta = ResolveBufferMeta(key, buffer);
  if ((meta.bind_flags & D3D11_BIND_CONSTANT_BUFFER) != 0u) return false;
  return meta.usage == D3D11_USAGE_DYNAMIC || meta.ever_cpu_written;
}

inline ID3D11DeviceContext1* ResolveContext1(ID3D11DeviceContext* ctx) {
  if (ctx == nullptr) return nullptr;
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.context1.find(ctx); it != g_state.context1.end()) {
      return it->second;
    }
  }
  ID3D11DeviceContext1* ctx1 = nullptr;
  if (FAILED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1))) || ctx1 == nullptr) return nullptr;
  bool discard = false;
  ID3D11DeviceContext1* resolved = nullptr;
  {
    const std::unique_lock lock(g_state.mutex);
    const auto [it, inserted] = g_state.context1.emplace(ctx, ctx1);
    resolved = it->second;
    discard = !inserted;
  }
  if (discard) ctx1->Release();
  return resolved;
}

inline void CaptureState(ID3D11DeviceContext* ctx, ID3D11DeviceContext1* ctx1, DrawState* state) {
  *state = DrawState{};
  ctx->VSGetShader(&state->vs, nullptr, nullptr);
  ctx->PSGetShader(&state->ps, nullptr, nullptr);
  ctx->IAGetInputLayout(&state->il);
  ctx->IAGetPrimitiveTopology(&state->topo);
  ctx->IAGetVertexBuffers(0u, 4u, state->vbs, state->vb_strides, state->vb_offsets);
  ctx->IAGetIndexBuffer(&state->ib, &state->ib_fmt, &state->ib_offset);
  if (ctx1 != nullptr) {
    ctx1->VSGetConstantBuffers1(0u, CB_SLOT_COUNT, state->vs_cbs, state->vs_cb_first, state->vs_cb_num);
    ctx1->PSGetConstantBuffers1(0u, CB_SLOT_COUNT, state->ps_cbs, state->ps_cb_first, state->ps_cb_num);
  } else {
    ctx->VSGetConstantBuffers(0u, CB_SLOT_COUNT, state->vs_cbs);
    ctx->PSGetConstantBuffers(0u, CB_SLOT_COUNT, state->ps_cbs);
  }
  ctx->VSGetShaderResources(0u, 8u, state->vs_srvs);
  ctx->PSGetShaderResources(0u, 16u, state->ps_srvs);
  ctx->PSGetSamplers(0u, 16u, state->ps_samplers);
  ctx->RSGetState(&state->rs);
  ctx->OMGetBlendState(&state->bs, state->blend_factor, &state->sample_mask);
  ctx->OMGetDepthStencilState(&state->orig_dss, &state->stencil_ref);
}

inline void ReleaseState(DrawState* state) {
  const auto release = [](IUnknown* pointer) {
    if (pointer != nullptr) {
      pointer->Release();
    }
  };
  release(state->vs);
  release(state->ps);
  release(state->il);
  for (auto* buffer : state->vbs) {
    release(buffer);
  }
  release(state->ib);
  for (auto* buffer : state->vs_cbs) {
    release(buffer);
  }
  for (auto* buffer : state->ps_cbs) {
    release(buffer);
  }
  for (auto* srv : state->vs_srvs) {
    release(srv);
  }
  for (auto* srv : state->ps_srvs) {
    release(srv);
  }
  for (auto* sampler : state->ps_samplers) {
    release(sampler);
  }
  release(state->rs);
  release(state->bs);
  release(state->orig_dss);
  *state = DrawState{};
}

inline void ApplyConstantBuffers(ID3D11DeviceContext* ctx, ID3D11DeviceContext1* ctx1,
                                 const DrawState& state, ID3D11Buffer* cb_ring) {
  ID3D11Buffer* vs_cbs[CB_SLOT_COUNT] = {};
  UINT vs_first[CB_SLOT_COUNT] = {};
  UINT vs_num[CB_SLOT_COUNT] = {};
  ID3D11Buffer* ps_cbs[CB_SLOT_COUNT] = {};
  UINT ps_first[CB_SLOT_COUNT] = {};
  UINT ps_num[CB_SLOT_COUNT] = {};
  for (uint32_t index = 0u; index < CB_SLOT_COUNT; ++index) {
    if (state.vs_cb_from_ring[index]) {
      vs_cbs[index] = cb_ring;
      vs_first[index] = state.vs_cb_ring_first[index];
      vs_num[index] = state.vs_cb_ring_num[index];
    } else {
      vs_cbs[index] = state.vs_cbs[index];
      vs_first[index] = state.vs_cb_first[index];
      vs_num[index] = state.vs_cb_num[index];
    }
    if (state.ps_cb_from_ring[index]) {
      ps_cbs[index] = cb_ring;
      ps_first[index] = state.ps_cb_ring_first[index];
      ps_num[index] = state.ps_cb_ring_num[index];
    } else {
      ps_cbs[index] = state.ps_cbs[index];
      ps_first[index] = state.ps_cb_first[index];
      ps_num[index] = state.ps_cb_num[index];
    }
  }
  if (ctx1 != nullptr) {
    ctx1->VSSetConstantBuffers1(0u, CB_SLOT_COUNT, vs_cbs, vs_first, vs_num);
    ctx1->PSSetConstantBuffers1(0u, CB_SLOT_COUNT, ps_cbs, ps_first, ps_num);
  } else {
    ctx->VSSetConstantBuffers(0u, CB_SLOT_COUNT, vs_cbs);
    ctx->PSSetConstantBuffers(0u, CB_SLOT_COUNT, ps_cbs);
  }
}

inline void ApplyState(ID3D11DeviceContext* ctx, ID3D11DeviceContext1* ctx1,
                       const DrawState& state, ID3D11DepthStencilState* dss,
                       ID3D11Buffer* cb_ring) {
  ctx->VSSetShader(state.vs, nullptr, 0u);
  ctx->PSSetShader(state.ps, nullptr, 0u);
  ctx->IASetInputLayout(state.il);
  ctx->IASetPrimitiveTopology(state.topo);
  ctx->IASetVertexBuffers(0u, 4u, state.vbs, state.vb_strides, state.vb_offsets);
  ctx->IASetIndexBuffer(state.ib, state.ib_fmt, state.ib_offset);
  ApplyConstantBuffers(ctx, ctx1, state, cb_ring);
  ctx->VSSetShaderResources(0u, 8u, state.vs_srvs);
  ctx->PSSetShaderResources(0u, 16u, state.ps_srvs);
  ctx->PSSetSamplers(0u, 16u, state.ps_samplers);
  ctx->RSSetState(state.rs);
  ctx->OMSetBlendState(state.bs, state.blend_factor, state.sample_mask);
  ctx->OMSetDepthStencilState(dss, state.stencil_ref);
}

inline ID3D11DepthStencilState* ResolveEqualDss(ID3D11DeviceContext* ctx,
                                                 ID3D11DepthStencilState* original) {
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.equal_dss.find(original); it != g_state.equal_dss.end()) {
      return it->second;
    }
  }
  if (ctx == nullptr) return nullptr;
  D3D11_DEPTH_STENCIL_DESC desc = {};
  desc.DepthEnable = TRUE;
  desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  desc.DepthFunc = D3D11_COMPARISON_LESS;
  desc.StencilEnable = FALSE;
  desc.StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK;
  desc.StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK;
  desc.FrontFace.StencilFailOp = D3D11_STENCIL_OP_KEEP;
  desc.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
  desc.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP;
  desc.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
  desc.BackFace = desc.FrontFace;
  if (original != nullptr) {
    original->GetDesc(&desc);
  }
  desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
  desc.DepthFunc = D3D11_COMPARISON_EQUAL;
  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  if (device == nullptr) return nullptr;
  ID3D11DepthStencilState* created = nullptr;
  const HRESULT hr = device->CreateDepthStencilState(&desc, &created);
  device->Release();
  if (FAILED(hr) || created == nullptr) {
    if (created != nullptr) {
      created->Release();
    }
    return nullptr;
  }
  const std::unique_lock lock(g_state.mutex);
  const auto [it, inserted] = g_state.equal_dss.emplace(original, created);
  if (inserted) return created;
  created->Release();
  return it->second;
}

inline ID3D11DeviceContext* ResolveContext(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr) return nullptr;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return nullptr;
  return reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
}

inline void FlushPending(ID3D11DeviceContext* ctx, bool restore_current_om) {
  if (!g_has_pending.load(std::memory_order_acquire)) return;
  std::vector<PendingDraw> draws;
  ID3D11DeviceContext* batch_context = nullptr;
  ID3D11RenderTargetView* batch_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* batch_dsv = nullptr;
  D3D11_VIEWPORT batch_viewports[MAX_VIEWPORTS] = {};
  UINT batch_viewport_count = 0u;
  std::vector<uint8_t> ring_bytes;
  ID3D11Buffer* cb_ring = nullptr;
  {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.pending.empty()) {
      g_state.depth_only_batch = false;
      g_has_pending.store(false, std::memory_order_release);
      return;
    }
    draws.swap(g_state.pending);
    batch_context = g_state.batch_context;
    g_state.batch_context = nullptr;
    for (uint32_t index = 0u; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
      batch_rtvs[index] = g_state.batch_rtvs[index];
      g_state.batch_rtvs[index] = nullptr;
    }
    batch_dsv = g_state.batch_dsv;
    g_state.batch_dsv = nullptr;
    batch_viewport_count = g_state.batch_viewport_count;
    g_state.batch_viewport_count = 0u;
    for (uint32_t index = 0u; index < MAX_VIEWPORTS; ++index) {
      batch_viewports[index] = g_state.batch_viewports[index];
      g_state.batch_viewports[index] = D3D11_VIEWPORT{};
    }
    ring_bytes.swap(g_state.ring_staging);
    cb_ring = g_state.cb_ring;
    g_state.depth_only_batch = false;
    g_state.frame.flushes += 1u;
    g_has_pending.store(false, std::memory_order_release);
  }
  if (ctx == nullptr) ctx = batch_context;
  const auto release_resources = [&]() {
    for (auto& draw : draws) {
      ReleaseState(&draw.state);
      if (draw.args_buf != nullptr) {
        draw.args_buf->Release();
        draw.args_buf = nullptr;
      }
    }
    draws.clear();
    for (auto*& rtv : batch_rtvs) {
      if (rtv != nullptr) {
        rtv->Release();
        rtv = nullptr;
      }
    }
    if (batch_dsv != nullptr) {
      batch_dsv->Release();
      batch_dsv = nullptr;
    }
  };
  if (ctx == nullptr) {
    release_resources();
    return;
  }
  ID3D11DeviceContext1* ctx1 = ResolveContext1(ctx);
  if (ctx1 == nullptr) {
    release_resources();
    return;
  }

  ID3D11HullShader* saved_hs = nullptr;
  ID3D11DomainShader* saved_ds = nullptr;
  ID3D11GeometryShader* saved_gs = nullptr;
  ctx->HSGetShader(&saved_hs, nullptr, nullptr);
  ctx->DSGetShader(&saved_ds, nullptr, nullptr);
  ctx->GSGetShader(&saved_gs, nullptr, nullptr);
  DrawState saved_state{};
  CaptureState(ctx, ctx1, &saved_state);
  ID3D11RenderTargetView* saved_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* saved_dsv = nullptr;
  if (restore_current_om) {
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtvs, &saved_dsv);
  }
  UINT saved_viewport_count = MAX_VIEWPORTS;
  D3D11_VIEWPORT saved_viewports[MAX_VIEWPORTS] = {};
  ctx->RSGetViewports(&saved_viewport_count, saved_viewports);

  g_in_zprepass = true;
  if (!ring_bytes.empty() && cb_ring != nullptr) {
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(ctx->Map(cb_ring, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped))) {
      if (mapped.pData != nullptr) {
        std::memcpy(mapped.pData, ring_bytes.data(), ring_bytes.size());
      }
      ctx->Unmap(cb_ring, 0u);
    }
  }
  ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, batch_rtvs, batch_dsv);
  ctx->RSSetViewports(batch_viewport_count, batch_viewports);
  ctx->HSSetShader(nullptr, nullptr, 0u);
  ctx->DSSetShader(nullptr, nullptr, 0u);
  ctx->GSSetShader(nullptr, nullptr, 0u);

  bool has_previous = false;
  ID3D11VertexShader* prev_vs = nullptr;
  ID3D11PixelShader* prev_ps = nullptr;
  ID3D11InputLayout* prev_il = nullptr;
  D3D11_PRIMITIVE_TOPOLOGY prev_topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  ID3D11Buffer* prev_ib = nullptr;
  DXGI_FORMAT prev_ib_fmt = DXGI_FORMAT_UNKNOWN;
  UINT prev_ib_offset = 0u;
  ID3D11RasterizerState* prev_rs = nullptr;
  ID3D11BlendState* prev_bs = nullptr;
  float prev_blend_factor[4] = {};
  UINT prev_sample_mask = 0u;
  ID3D11DepthStencilState* prev_dss = nullptr;
  UINT prev_stencil_ref = 0u;
  for (auto& draw : draws) {
    ID3D11DepthStencilState* equal_dss = ResolveEqualDss(ctx, draw.state.orig_dss);
    if (equal_dss == nullptr) continue;
    const DrawState& state = draw.state;
    if (!has_previous) {
      ApplyState(ctx, ctx1, state, equal_dss, cb_ring);
      has_previous = true;
      prev_vs = state.vs;
      prev_ps = state.ps;
      prev_il = state.il;
      prev_topo = state.topo;
      prev_ib = state.ib;
      prev_ib_fmt = state.ib_fmt;
      prev_ib_offset = state.ib_offset;
      prev_rs = state.rs;
      prev_bs = state.bs;
      for (uint32_t index = 0u; index < 4u; ++index) {
        prev_blend_factor[index] = state.blend_factor[index];
      }
      prev_sample_mask = state.sample_mask;
      prev_dss = equal_dss;
      prev_stencil_ref = state.stencil_ref;
    } else {
      if (state.vs != prev_vs) {
        ctx->VSSetShader(state.vs, nullptr, 0u);
        prev_vs = state.vs;
      }
      if (state.ps != prev_ps) {
        ctx->PSSetShader(state.ps, nullptr, 0u);
        prev_ps = state.ps;
      }
      if (state.il != prev_il) {
        ctx->IASetInputLayout(state.il);
        prev_il = state.il;
      }
      if (state.topo != prev_topo) {
        ctx->IASetPrimitiveTopology(state.topo);
        prev_topo = state.topo;
      }
      if (state.ib != prev_ib || state.ib_fmt != prev_ib_fmt || state.ib_offset != prev_ib_offset) {
        ctx->IASetIndexBuffer(state.ib, state.ib_fmt, state.ib_offset);
        prev_ib = state.ib;
        prev_ib_fmt = state.ib_fmt;
        prev_ib_offset = state.ib_offset;
      }
      ctx->IASetVertexBuffers(0u, 4u, state.vbs, state.vb_strides, state.vb_offsets);
      ApplyConstantBuffers(ctx, ctx1, state, cb_ring);
      ctx->VSSetShaderResources(0u, 8u, state.vs_srvs);
      ctx->PSSetShaderResources(0u, 16u, state.ps_srvs);
      ctx->PSSetSamplers(0u, 16u, state.ps_samplers);
      if (state.rs != prev_rs) {
        ctx->RSSetState(state.rs);
        prev_rs = state.rs;
      }
      if (state.bs != prev_bs
          || std::memcmp(state.blend_factor, prev_blend_factor, sizeof(prev_blend_factor)) != 0
          || state.sample_mask != prev_sample_mask) {
        ctx->OMSetBlendState(state.bs, state.blend_factor, state.sample_mask);
        prev_bs = state.bs;
        for (uint32_t index = 0u; index < 4u; ++index) {
          prev_blend_factor[index] = state.blend_factor[index];
        }
        prev_sample_mask = state.sample_mask;
      }
      if (equal_dss != prev_dss || state.stencil_ref != prev_stencil_ref) {
        ctx->OMSetDepthStencilState(equal_dss, state.stencil_ref);
        prev_dss = equal_dss;
        prev_stencil_ref = state.stencil_ref;
      }
    }
    if (draw.kind == DrawKind::DRAW_INDEXED) {
      ctx->DrawIndexedInstanced(draw.index_count, draw.instance_count, draw.first_index,
                                draw.vertex_offset, draw.first_instance);
    } else {
      ctx->DrawIndexedInstancedIndirect(draw.args_buf, draw.args_offset);
    }
  }
  ApplyState(ctx, ctx1, saved_state, saved_state.orig_dss, nullptr);
  ctx->RSSetViewports(saved_viewport_count, saved_viewports);
  ctx->HSSetShader(saved_hs, nullptr, 0u);
  ctx->DSSetShader(saved_ds, nullptr, 0u);
  ctx->GSSetShader(saved_gs, nullptr, 0u);
  if (restore_current_om) {
    ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtvs, saved_dsv);
  } else {
    ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, batch_rtvs, batch_dsv);
  }
  g_in_zprepass = false;

  ReleaseState(&saved_state);
  for (auto& draw : draws) {
    ReleaseState(&draw.state);
    if (draw.args_buf != nullptr) {
      draw.args_buf->Release();
    }
  }
  for (auto* rtv : saved_rtvs) {
    if (rtv != nullptr) {
      rtv->Release();
    }
  }
  if (saved_dsv != nullptr) {
    saved_dsv->Release();
  }
  for (auto* rtv : batch_rtvs) {
    if (rtv != nullptr) {
      rtv->Release();
    }
  }
  if (batch_dsv != nullptr) {
    batch_dsv->Release();
  }
  if (saved_hs != nullptr) {
    saved_hs->Release();
  }
  if (saved_ds != nullptr) {
    saved_ds->Release();
  }
  if (saved_gs != nullptr) {
    saved_gs->Release();
  }
}

inline void FlushForCommandList(reshade::api::command_list* cmd_list, bool restore_current_om) {
  if (!g_has_pending.load(std::memory_order_acquire)) return;
  auto* ctx = ResolveContext(cmd_list);
  if (ctx != nullptr) {
    FlushPending(ctx, restore_current_om);
  }
}

inline bool TryBatchDraw(reshade::api::command_list* cmd_list, PendingDraw* pending) {
  if (pending == nullptr || g_in_zprepass) return false;
  auto* ctx = ResolveContext(cmd_list);
  if (ctx == nullptr) return false;
  if (!g_enabled.load(std::memory_order_relaxed)) {
    FlushPending(ctx, false);
    return false;
  }
  ID3D11DeviceContext1* ctx1 = ResolveContext1(ctx);
  if (ctx1 == nullptr) return false;
  const uint64_t native_key = cmd_list->get_native();
  bool classified = false;
  bool hs_active = true;
  bool ds_active = true;
  bool gs_active = true;
  bool depth_only = false;
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.active.find(native_key); it != g_state.active.end()) {
      classified = it->second.ps_classified;
      hs_active = it->second.hs_active;
      ds_active = it->second.ds_active;
      gs_active = it->second.gs_active;
    }
    depth_only = g_state.depth_only_batch;
  }
  const auto skip_draw = [ctx]() {
    FlushPending(ctx, false);
    const std::unique_lock lock(g_state.mutex);
    g_state.frame.skipped += 1u;
  };
  if (!classified) {
    FlushPending(ctx, false);
    return false;
  }
  if (hs_active || ds_active || gs_active) {
    skip_draw();
    return false;
  }
  ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  const auto release_targets = [&rtvs, &dsv]() {
    for (auto*& rtv : rtvs) {
      if (rtv != nullptr) {
        rtv->Release();
        rtv = nullptr;
      }
    }
    if (dsv != nullptr) {
      dsv->Release();
      dsv = nullptr;
    }
  };
  if (!depth_only) {
    falcom_opt::state_cache::TargetState target_state{};
    if (falcom_opt::state_cache::GetTargetState(native_key, &target_state) && target_state.valid_om
        && (target_state.rtv_count < 3u || target_state.dsv_handle == 0u)) {
      skip_draw();
      return false;
    }
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
    uint32_t rtv_count = 0u;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv_count += 1u;
      }
    }
    if (rtv_count < 3u || dsv == nullptr) {
      release_targets();
      skip_draw();
      return false;
    }
  }
  ID3D11DepthStencilState* orig_dss = nullptr;
  UINT orig_stencil_ref = 0u;
  ctx->OMGetDepthStencilState(&orig_dss, &orig_stencil_ref);
  D3D11_DEPTH_STENCIL_DESC depth_desc = {};
  depth_desc.DepthEnable = TRUE;
  depth_desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
  depth_desc.DepthFunc = D3D11_COMPARISON_LESS;
  if (orig_dss != nullptr) {
    orig_dss->GetDesc(&depth_desc);
  }
  const bool depth_func_ok = depth_desc.DepthFunc == D3D11_COMPARISON_GREATER_EQUAL
      || depth_desc.DepthFunc == D3D11_COMPARISON_GREATER
      || depth_desc.DepthFunc == D3D11_COMPARISON_LESS_EQUAL
      || depth_desc.DepthFunc == D3D11_COMPARISON_LESS;
  const bool depth_ok = depth_desc.DepthEnable == TRUE
      && depth_desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL && depth_func_ok;
  if (!depth_ok) {
    if (orig_dss != nullptr) {
      orig_dss->Release();
    }
    release_targets();
    skip_draw();
    return false;
  }
  ID3D11BlendState* blend = nullptr;
  float blend_factor[4] = {};
  UINT sample_mask = 0u;
  ctx->OMGetBlendState(&blend, blend_factor, &sample_mask);
  bool blend_ok = true;
  if (blend != nullptr) {
    D3D11_BLEND_DESC blend_desc = {};
    blend->GetDesc(&blend_desc);
    if (blend_desc.RenderTarget[0].BlendEnable) {
      blend_ok = false;
    }
    blend->Release();
  }
  if (!blend_ok) {
    if (orig_dss != nullptr) {
      orig_dss->Release();
    }
    release_targets();
    skip_draw();
    return false;
  }
  ID3D11DepthStencilState* equal_dss = ResolveEqualDss(ctx, orig_dss);
  if (orig_dss != nullptr) {
    orig_dss->Release();
  }
  if (equal_dss == nullptr) {
    release_targets();
    skip_draw();
    return false;
  }

  CaptureState(ctx, ctx1, &pending->state);
  bool dynamic_unsafe = false;
  for (auto* vb : pending->state.vbs) {
    if (vb != nullptr
        && IsDynamicNonCbBuffer(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(vb)), vb)) {
      dynamic_unsafe = true;
      break;
    }
  }
  if (!dynamic_unsafe && pending->state.ib != nullptr) {
    dynamic_unsafe = IsDynamicNonCbBuffer(
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pending->state.ib)), pending->state.ib);
  }
  if (!dynamic_unsafe && pending->args_buf != nullptr) {
    dynamic_unsafe = IsDynamicNonCbBuffer(
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(pending->args_buf)), pending->args_buf);
  }
  if (!dynamic_unsafe) {
    for (auto* srv : pending->state.vs_srvs) {
      if (srv == nullptr) continue;
      ID3D11Resource* resource = nullptr;
      srv->GetResource(&resource);
      if (resource == nullptr) continue;
      D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      resource->GetType(&dimension);
      if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) {
        auto* buffer = static_cast<ID3D11Buffer*>(resource);
        if (IsDynamicNonCbBuffer(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer)), buffer)) {
          dynamic_unsafe = true;
        }
      }
      resource->Release();
      if (dynamic_unsafe) break;
    }
  }
  if (dynamic_unsafe) {
    ReleaseState(&pending->state);
    release_targets();
    skip_draw();
    return false;
  }

  ID3D11Buffer* cb_ring = nullptr;
  bool cb_ring_failed = false;
  {
    const std::shared_lock lock(g_state.mutex);
    cb_ring_failed = g_state.cb_ring_failed;
    cb_ring = g_state.cb_ring;
  }
  if (cb_ring_failed) {
    ReleaseState(&pending->state);
    release_targets();
    return false;
  }
  if (cb_ring == nullptr) {
    auto* native_device = reinterpret_cast<ID3D11Device*>(
        static_cast<uintptr_t>(cmd_list->get_device()->get_native()));  // NOLINT(performance-no-int-to-ptr)
    D3D11_BUFFER_DESC ring_desc = {};
    ring_desc.ByteWidth = CB_RING_SIZE;
    ring_desc.Usage = D3D11_USAGE_DYNAMIC;
    ring_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ring_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Buffer* created = nullptr;
    if (native_device == nullptr
        || FAILED(native_device->CreateBuffer(&ring_desc, nullptr, &created)) || created == nullptr) {
      if (created != nullptr) {
        created->Release();
      }
      {
        const std::unique_lock lock(g_state.mutex);
        g_state.cb_ring_failed = true;
      }
      ReleaseState(&pending->state);
      release_targets();
      return false;
    }
    ID3D11Buffer* discard = nullptr;
    {
      const std::unique_lock lock(g_state.mutex);
      if (g_state.cb_ring == nullptr) {
        g_state.cb_ring = created;
        g_state.ring_staging.reserve(CB_RING_SIZE);
        cb_ring = created;
      } else {
        cb_ring = g_state.cb_ring;
        discard = created;
      }
    }
    if (discard != nullptr) {
      discard->Release();
    }
  }

  bool start_batch = !depth_only;
  const auto compute_ring_required = [pending]() -> uint64_t {
    const std::shared_lock lock(g_state.mutex);
    uint64_t total = g_state.ring_staging.size();
    const auto add_slot = [&total](ID3D11Buffer* buffer, UINT first, UINT num) {
      if (buffer == nullptr) return;
      const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer));
      const auto it = g_state.cb_shadow.find(key);
      if (it == g_state.cb_shadow.end()) return;
      const uint64_t shadow_size = it->second.size();
      uint64_t start = static_cast<uint64_t>(first) * 16u;
      uint64_t end = num == 0u ? shadow_size : static_cast<uint64_t>(first + num) * 16u;
      if (start > shadow_size) start = shadow_size;
      if (end > shadow_size) end = shadow_size;
      if (end <= start) return;
      const uint64_t size = end - start;
      total += (size + (CB_RING_ALIGN - 1u)) & ~static_cast<uint64_t>(CB_RING_ALIGN - 1u);
    };
    for (uint32_t index = 0u; index < CB_SLOT_COUNT; ++index) {
      add_slot(pending->state.vs_cbs[index], pending->state.vs_cb_first[index],
               pending->state.vs_cb_num[index]);
      add_slot(pending->state.ps_cbs[index], pending->state.ps_cb_first[index],
               pending->state.ps_cb_num[index]);
    }
    return total;
  };
  if (compute_ring_required() > CB_RING_SIZE) {
    FlushPending(ctx, false);
    start_batch = true;
    release_targets();
    ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
    uint32_t rtv_count = 0u;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv_count += 1u;
      }
    }
    if (rtv_count < 3u || dsv == nullptr) {
      ReleaseState(&pending->state);
      release_targets();
      skip_draw();
      return false;
    }
  }
  ID3D11Buffer* release_cbs[CB_SLOT_COUNT * 2u] = {};
  uint32_t release_cb_count = 0u;
  {
    const std::unique_lock lock(g_state.mutex);
    const auto pack_slot = [&release_cbs, &release_cb_count](
                               ID3D11Buffer*& buffer, UINT first, UINT num, bool& from_ring,
                               UINT& ring_first, UINT& ring_num) {
      if (buffer == nullptr) return;
      const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buffer));
      const auto it = g_state.cb_shadow.find(key);
      if (it == g_state.cb_shadow.end()) return;
      const auto& shadow = it->second;
      const uint64_t shadow_size = shadow.size();
      uint64_t start = static_cast<uint64_t>(first) * 16u;
      uint64_t end = num == 0u ? shadow_size : static_cast<uint64_t>(first + num) * 16u;
      if (start > shadow_size) start = shadow_size;
      if (end > shadow_size) end = shadow_size;
      if (end <= start) return;
      const uint64_t size = end - start;
      const uint64_t aligned = (size + (CB_RING_ALIGN - 1u)) & ~static_cast<uint64_t>(CB_RING_ALIGN - 1u);
      const uint64_t ring_offset = g_state.ring_staging.size();
      if (ring_offset + aligned > CB_RING_SIZE) return;
      g_state.ring_staging.resize(ring_offset + aligned, 0u);
      std::memcpy(g_state.ring_staging.data() + ring_offset, shadow.data() + start,
                  static_cast<size_t>(size));
      from_ring = true;
      ring_first = static_cast<UINT>(ring_offset / 16u);
      ring_num = static_cast<UINT>(aligned / 16u);
      if (release_cb_count < CB_SLOT_COUNT * 2u) {
        release_cbs[release_cb_count++] = buffer;
      }
      buffer = nullptr;
    };
    for (uint32_t index = 0u; index < CB_SLOT_COUNT; ++index) {
      pack_slot(pending->state.vs_cbs[index], pending->state.vs_cb_first[index],
                pending->state.vs_cb_num[index], pending->state.vs_cb_from_ring[index],
                pending->state.vs_cb_ring_first[index], pending->state.vs_cb_ring_num[index]);
      pack_slot(pending->state.ps_cbs[index], pending->state.ps_cb_first[index],
                pending->state.ps_cb_num[index], pending->state.ps_cb_from_ring[index],
                pending->state.ps_cb_ring_first[index], pending->state.ps_cb_ring_num[index]);
    }
  }
  for (uint32_t index = 0u; index < release_cb_count; ++index) {
    if (release_cbs[index] != nullptr) {
      release_cbs[index]->Release();
    }
  }

  UINT viewport_count = 0u;
  D3D11_VIEWPORT viewports[MAX_VIEWPORTS] = {};
  if (start_batch) {
    viewport_count = MAX_VIEWPORTS;
    ctx->RSGetViewports(&viewport_count, viewports);
  }
  g_in_zprepass = true;
  if (start_batch) {
    ctx->OMSetRenderTargets(0u, nullptr, dsv);
  }
  ctx->PSSetShader(nullptr, nullptr, 0u);
  if (pending->kind == DrawKind::DRAW_INDEXED) {
    ctx->DrawIndexedInstanced(pending->index_count, pending->instance_count, pending->first_index,
                              pending->vertex_offset, pending->first_instance);
  } else {
    ctx->DrawIndexedInstancedIndirect(pending->args_buf, pending->args_offset);
  }
  ctx->PSSetShader(pending->state.ps, nullptr, 0u);
  g_in_zprepass = false;

  bool batch_full = false;
  {
    const std::unique_lock lock(g_state.mutex);
    if (start_batch) {
      g_state.batch_context = ctx;
      for (uint32_t index = 0u; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
        g_state.batch_rtvs[index] = rtvs[index];
        rtvs[index] = nullptr;
      }
      g_state.batch_dsv = dsv;
      dsv = nullptr;
      g_state.batch_viewport_count = viewport_count;
      for (uint32_t index = 0u; index < MAX_VIEWPORTS; ++index) {
        g_state.batch_viewports[index] = viewports[index];
      }
      g_state.depth_only_batch = true;
    }
    if (g_state.ring_staging.size() > g_state.frame.max_ring_bytes) {
      g_state.frame.max_ring_bytes = g_state.ring_staging.size();
    }
    g_state.frame.batched += 1u;
    g_state.pending.push_back(std::move(*pending));
    batch_full = g_state.pending.size() >= MAX_BATCH;
    g_has_pending.store(true, std::memory_order_release);
  }
  release_targets();
  if (batch_full) {
    FlushPending(ctx, false);
  }
  return true;
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  namespace dxbc = falcom_world::dxbc;
  namespace contract = falcom_world::contract;
  bool opaque_gbuffer_ps = false;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    if (subobject.type != reshade::api::pipeline_subobject_type::pixel_shader || subobject.count == 0u
        || subobject.data == nullptr) {
      continue;
    }
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const auto reflection = dxbc::Parse(desc->code, desc->code_size);
    if (!reflection.valid || reflection.program_type != 0xFFFFu) continue;
    if (contract::ClassifyPixelShader(reflection) != contract::PsClass::Opaque
        || reflection.has_discard || reflection.outputs.size() < 3u) {
      continue;
    }
    bool has_depth_output = false;
    for (const auto& output : reflection.outputs) {
      if (output.semantic == "SV_Depth" || output.semantic == "SV_DepthGreaterEqual"
          || output.semantic == "SV_DepthLessEqual") {
        has_depth_output = true;
        break;
      }
    }
    if (has_depth_output) continue;
    opaque_gbuffer_ps = true;
    break;
  }
  if (!opaque_gbuffer_ps) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.classified.emplace(info->pipeline.handle, true);
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.classified.erase(pipeline.handle);
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (g_in_zprepass || cmd_list == nullptr) return;
  const bool bind_ps = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) != 0u;
  const bool bind_hs = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::hull_shader) != 0u;
  const bool bind_ds = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::domain_shader) != 0u;
  const bool bind_gs = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::geometry_shader) != 0u;
  if (!bind_ps && !bind_hs && !bind_ds && !bind_gs) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_state.mutex);
  auto& active = g_state.active[native_key];
  if (bind_ps) {
    active.ps_classified = pipeline.handle != 0u
        && g_state.classified.find(pipeline.handle) != g_state.classified.end();
  }
  if (bind_hs) active.hs_active = pipeline.handle != 0u;
  if (bind_ds) active.ds_active = pipeline.handle != 0u;
  if (bind_gs) active.gs_active = pipeline.handle != 0u;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t /*vertex_count*/,
                   uint32_t /*instance_count*/, uint32_t /*first_vertex*/,
                   uint32_t /*first_instance*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list, false);
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count,
                          uint32_t instance_count, uint32_t first_index, int32_t vertex_offset,
                          uint32_t first_instance) {
  if (g_in_zprepass) return false;
  PendingDraw pending{};
  pending.kind = DrawKind::DRAW_INDEXED;
  pending.index_count = index_count;
  pending.instance_count = instance_count;
  pending.first_index = first_index;
  pending.vertex_offset = vertex_offset;
  pending.first_instance = first_instance;
  return TryBatchDraw(cmd_list, &pending);
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list,
                                     reshade::api::indirect_command type, reshade::api::resource buffer,
                                     uint64_t offset, uint32_t /*draw_count*/, uint32_t /*stride*/) {
  if (g_in_zprepass) return false;
  auto* ctx = ResolveContext(cmd_list);
  if (ctx == nullptr) return false;
  if (type != reshade::api::indirect_command::draw_indexed) {
    FlushPending(ctx, false);
    return false;
  }
  auto* args_buf = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle));  // NOLINT(performance-no-int-to-ptr)
  if (args_buf == nullptr) {
    FlushPending(ctx, false);
    return false;
  }
  PendingDraw pending{};
  pending.kind = DrawKind::DRAW_INDEXED_INDIRECT;
  pending.args_buf = args_buf;
  pending.args_offset = static_cast<UINT>(offset);
  args_buf->AddRef();
  if (!TryBatchDraw(cmd_list, &pending)) {
    args_buf->Release();
    return false;
  }
  return true;
}

inline void OnBindRenderTargetsAndDepthStencil(reshade::api::command_list* cmd_list,
                                               uint32_t /*count*/,
                                               const reshade::api::resource_view* /*rtvs*/,
                                               reshade::api::resource_view /*dsv*/) {
  if (g_in_zprepass) return;
  FlushForCommandList(cmd_list, true);
}

inline void OnBindViewports(reshade::api::command_list* cmd_list, uint32_t /*first*/,
                            uint32_t /*count*/, const reshade::api::viewport* /*viewports*/) {
  if (g_in_zprepass) return;
  FlushForCommandList(cmd_list, false);
}

inline bool OnClearRenderTargetView(reshade::api::command_list* cmd_list,
                                    reshade::api::resource_view /*rtv*/, const float* /*color*/,
                                    uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list, false);
  return false;
}

inline bool OnClearDepthStencilView(reshade::api::command_list* cmd_list,
                                    reshade::api::resource_view /*dsv*/, const float* /*depth*/,
                                    const uint8_t* /*stencil*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list, false);
  return false;
}

inline bool OnCopyResource(reshade::api::command_list* cmd_list, reshade::api::resource /*source*/,
                           reshade::api::resource /*dest*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list, false);
  return false;
}

inline bool OnCopyTextureRegion(reshade::api::command_list* cmd_list,
                                reshade::api::resource /*source*/,
                                uint32_t /*source_subresource*/,
                                const reshade::api::subresource_box* /*source_box*/,
                                reshade::api::resource /*dest*/, uint32_t /*dest_subresource*/,
                                const reshade::api::subresource_box* /*dest_box*/,
                                reshade::api::filter_mode /*filter*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list, false);
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t /*group_count_x*/,
                       uint32_t /*group_count_y*/, uint32_t /*group_count_z*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list, false);
  return false;
}

inline bool PendingReferencesBuffer(uint64_t buffer_handle) {
  if (buffer_handle == 0u || !g_has_pending.load(std::memory_order_acquire)) return false;
  auto* target = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer_handle));  // NOLINT(performance-no-int-to-ptr)
  const std::shared_lock lock(g_state.mutex);
  for (const auto& draw : g_state.pending) {
    if (draw.args_buf == target || draw.state.ib == target) return true;
    for (auto* cb : draw.state.vs_cbs) {
      if (cb == target) return true;
    }
    for (auto* cb : draw.state.ps_cbs) {
      if (cb == target) return true;
    }
    for (auto* vb : draw.state.vbs) {
      if (vb == target) return true;
    }
  }
  return false;
}

inline void OnMapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource,
                              uint64_t offset, uint64_t size, reshade::api::map_access access,
                              void** data) {
  if (g_in_zprepass || resource.handle == 0u || data == nullptr || *data == nullptr) return;
  auto* native_buffer = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(resource.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_buffer == nullptr) return;
  const BufferMeta meta = ResolveBufferMeta(resource.handle, native_buffer);
  if (meta.byte_width == 0u) return;
  const bool is_cb = (meta.bind_flags & D3D11_BIND_CONSTANT_BUFFER) != 0u;
  if (!is_cb) {
    {
      const std::unique_lock lock(g_state.mutex);
      auto [it, inserted] = g_state.buffer_meta.emplace(resource.handle, meta);
      if (!inserted) {
        it->second = meta;
      }
      it->second.ever_cpu_written = true;
    }
    return;
  }
  if (access == reshade::api::map_access::read_only) return;
  if (meta.byte_width > MAX_CB_SIZE) return;
  uint64_t start = offset;
  if (start > meta.byte_width) start = meta.byte_width;
  uint64_t length = size;
  if (length == 0u || length == UINT64_MAX) length = meta.byte_width - start;
  if (length > meta.byte_width - start) length = meta.byte_width - start;
  if (length == 0u) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.pending_cb_maps[resource.handle] = PendingCbMap{
      .data = *data,
      .offset = start,
      .size = length,
      .buffer_size = meta.byte_width,
  };
}

inline void OnUnmapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource resource) {
  if (g_in_zprepass || resource.handle == 0u) return;
  const std::unique_lock lock(g_state.mutex);
  const auto it = g_state.pending_cb_maps.find(resource.handle);
  if (it == g_state.pending_cb_maps.end()) return;
  const PendingCbMap mapping = it->second;
  g_state.pending_cb_maps.erase(it);
  if (mapping.data == nullptr || mapping.size == 0u || mapping.buffer_size == 0u
      || mapping.buffer_size > MAX_CB_SIZE || mapping.offset > mapping.buffer_size
      || mapping.size > mapping.buffer_size - mapping.offset) {
    return;
  }
  auto& shadow = g_state.cb_shadow[resource.handle];
  shadow.resize(mapping.buffer_size);
  std::memcpy(shadow.data() + mapping.offset, mapping.data, static_cast<size_t>(mapping.size));
}

inline bool OnUpdateBufferRegion(reshade::api::device* /*device*/, const void* data,
                                 reshade::api::resource dest, uint64_t dest_offset,
                                 uint64_t size) {
  if (g_in_zprepass) return false;
  if (dest.handle == 0u || data == nullptr) return false;
  auto* native_buffer = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(dest.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_buffer == nullptr) return false;
  const BufferMeta meta = ResolveBufferMeta(dest.handle, native_buffer);
  if (meta.byte_width == 0u) return false;
  const bool is_cb = (meta.bind_flags & D3D11_BIND_CONSTANT_BUFFER) != 0u;
  if (is_cb) {
    if (meta.byte_width > MAX_CB_SIZE) {
      if (PendingReferencesBuffer(dest.handle)) {
        FlushPending(nullptr, false);
      }
      return false;
    }
    uint64_t effective_size = size;
    if (effective_size == 0u || effective_size == UINT64_MAX) effective_size = meta.byte_width;
    if (dest_offset > meta.byte_width) return false;
    if (effective_size > meta.byte_width - dest_offset) {
      effective_size = meta.byte_width - dest_offset;
    }
    if (effective_size == 0u) return false;
    const std::unique_lock lock(g_state.mutex);
    auto& shadow = g_state.cb_shadow[dest.handle];
    shadow.resize(meta.byte_width);
    std::memcpy(shadow.data() + dest_offset, data, static_cast<size_t>(effective_size));
    return false;
  }
  {
    const std::unique_lock lock(g_state.mutex);
    auto [it, inserted] = g_state.buffer_meta.emplace(dest.handle, meta);
    if (!inserted) {
      it->second = meta;
    }
    it->second.ever_cpu_written = true;
  }
  if (PendingReferencesBuffer(dest.handle)) {
    FlushPending(nullptr, false);
  }
  return false;
}

inline void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource) {
  if (resource.handle == 0u) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.cb_shadow.erase(resource.handle);
  g_state.pending_cb_maps.erase(resource.handle);
  g_state.buffer_meta.erase(resource.handle);
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/,
                      const reshade::api::rect* /*dest_rect*/, uint32_t /*dirty_rect_count*/,
                      const reshade::api::rect* /*dirty_rects*/) {
  if (g_in_zprepass) return;
  SyncEnabled();
  ID3D11DeviceContext* ctx = nullptr;
  if (queue != nullptr) {
    auto* cmd_list = queue->get_immediate_command_list();
    if (cmd_list != nullptr) {
      auto* device = cmd_list->get_device();
      if (device != nullptr && device->get_api() == reshade::api::device_api::d3d11) {
        ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
      }
    }
  }
  FlushPending(ctx, false);
  Counters last;
  uint64_t classified_ps = 0u;
  uint64_t total_batched = 0u;
  {
    const std::unique_lock lock(g_state.mutex);
    g_state.last_frame = g_state.frame;
    g_state.total_batched += g_state.frame.batched;
    g_state.frame = Counters{};
    last = g_state.last_frame;
    classified_ps = static_cast<uint64_t>(g_state.classified.size());
    total_batched = g_state.total_batched;
  }
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  const double avg_batch = static_cast<double>(last.batched)
      / static_cast<double>(last.flushes > 0u ? last.flushes : 1u);
  const std::string section = std::format(
      "[zprepass]\n"
      "zprepass: {} | classified_ps={} | last_frame: batched={} flushes={} skipped={} "
      "| ring_kb={} avg_batch={:.1f} | total: batched={}",
      (g_enabled.load(std::memory_order_relaxed) ? "on" : "off"), classified_ps, last.batched,
      last.flushes, last.skipped, last.max_ring_bytes / 1024u, avg_batch, total_batched);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.zprepass_section = section;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  std::vector<PendingDraw> draws;
  ID3D11RenderTargetView* batch_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* batch_dsv = nullptr;
  std::vector<ID3D11DepthStencilState*> equal_states;
  std::unordered_map<ID3D11DeviceContext*, ID3D11DeviceContext1*> contexts1;
  ID3D11Buffer* cb_ring = nullptr;
  {
    const std::unique_lock lock(g_state.mutex);
    draws.swap(g_state.pending);
    for (uint32_t index = 0u; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
      batch_rtvs[index] = g_state.batch_rtvs[index];
      g_state.batch_rtvs[index] = nullptr;
    }
    batch_dsv = g_state.batch_dsv;
    g_state.batch_dsv = nullptr;
    g_state.batch_context = nullptr;
    g_state.batch_viewport_count = 0u;
    for (uint32_t index = 0u; index < MAX_VIEWPORTS; ++index) {
      g_state.batch_viewports[index] = D3D11_VIEWPORT{};
    }
    for (const auto& [key, state] : g_state.equal_dss) {
      (void)key;
      if (state != nullptr) {
        equal_states.push_back(state);
      }
    }
    g_state.equal_dss.clear();
    contexts1.swap(g_state.context1);
    cb_ring = g_state.cb_ring;
    g_state.cb_ring = nullptr;
    g_state.cb_ring_failed = false;
    g_state.depth_only_batch = false;
    g_state.ring_staging.clear();
    g_state.cb_shadow.clear();
    g_state.pending_cb_maps.clear();
    g_state.buffer_meta.clear();
    g_state.classified.clear();
    g_state.active.clear();
    g_state.frame = Counters{};
    g_state.last_frame = Counters{};
    g_state.total_batched = 0u;
    g_has_pending.store(false, std::memory_order_release);
  }
  for (auto& draw : draws) {
    ReleaseState(&draw.state);
    if (draw.args_buf != nullptr) {
      draw.args_buf->Release();
    }
  }
  for (auto* rtv : batch_rtvs) {
    if (rtv != nullptr) {
      rtv->Release();
    }
  }
  if (batch_dsv != nullptr) {
    batch_dsv->Release();
  }
  for (auto* state : equal_states) {
    if (state != nullptr) {
      state->Release();
    }
  }
  for (const auto& [context, context1] : contexts1) {
    (void)context;
    if (context1 != nullptr) {
      context1->Release();
    }
  }
  if (cb_ring != nullptr) {
    cb_ring->Release();
  }
}

}  // namespace falcom_opt::zprepass
