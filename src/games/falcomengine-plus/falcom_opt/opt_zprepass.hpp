#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <atomic>
#include <cstdint>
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

namespace falcom_opt::zprepass {

inline constexpr uint32_t MAX_BATCH = 128u;
inline constexpr uint32_t MAX_VIEWPORTS = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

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
  ID3D11Buffer* vs_cbs[8] = {};
  ID3D11Buffer* ps_cbs[8] = {};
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

struct Counters {
  uint64_t batched = 0u;
  uint64_t flushes = 0u;
  uint64_t skipped = 0u;
};

struct State {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, bool> classified;
  std::unordered_map<uint64_t, bool> active;
  std::unordered_map<ID3D11DepthStencilState*, ID3D11DepthStencilState*> equal_dss;
  std::vector<PendingDraw> pending;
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

inline void CaptureState(ID3D11DeviceContext* ctx, DrawState* state) {
  *state = DrawState{};
  ctx->VSGetShader(&state->vs, nullptr, nullptr);
  ctx->PSGetShader(&state->ps, nullptr, nullptr);
  ctx->IAGetInputLayout(&state->il);
  ctx->IAGetPrimitiveTopology(&state->topo);
  ctx->IAGetVertexBuffers(0u, 4u, state->vbs, state->vb_strides, state->vb_offsets);
  ctx->IAGetIndexBuffer(&state->ib, &state->ib_fmt, &state->ib_offset);
  ctx->VSGetConstantBuffers(0u, 8u, state->vs_cbs);
  ctx->PSGetConstantBuffers(0u, 8u, state->ps_cbs);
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

inline void ApplyState(ID3D11DeviceContext* ctx, const DrawState& state,
                       ID3D11DepthStencilState* dss) {
  ctx->VSSetShader(state.vs, nullptr, 0u);
  ctx->PSSetShader(state.ps, nullptr, 0u);
  ctx->IASetInputLayout(state.il);
  ctx->IASetPrimitiveTopology(state.topo);
  ctx->IASetVertexBuffers(0u, 4u, state.vbs, state.vb_strides, state.vb_offsets);
  ctx->IASetIndexBuffer(state.ib, state.ib_fmt, state.ib_offset);
  ctx->VSSetConstantBuffers(0u, 8u, state.vs_cbs);
  ctx->PSSetConstantBuffers(0u, 8u, state.ps_cbs);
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

inline void FlushPending(ID3D11DeviceContext* ctx) {
  if (!g_has_pending.load(std::memory_order_acquire)) return;
  std::vector<PendingDraw> draws;
  ID3D11DeviceContext* batch_context = nullptr;
  ID3D11RenderTargetView* batch_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* batch_dsv = nullptr;
  D3D11_VIEWPORT batch_viewports[MAX_VIEWPORTS] = {};
  UINT batch_viewport_count = 0u;
  {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.pending.empty()) {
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
    g_state.frame.flushes += 1u;
    g_has_pending.store(false, std::memory_order_release);
  }
  if (ctx == nullptr) ctx = batch_context;
  if (ctx == nullptr) {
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
    return;
  }

  ID3D11HullShader* saved_hs = nullptr;
  ID3D11DomainShader* saved_ds = nullptr;
  ID3D11GeometryShader* saved_gs = nullptr;
  ctx->HSGetShader(&saved_hs, nullptr, nullptr);
  ctx->DSGetShader(&saved_ds, nullptr, nullptr);
  ctx->GSGetShader(&saved_gs, nullptr, nullptr);
  DrawState saved_state{};
  CaptureState(ctx, &saved_state);
  ID3D11RenderTargetView* saved_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* saved_dsv = nullptr;
  ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtvs, &saved_dsv);
  UINT saved_viewport_count = MAX_VIEWPORTS;
  D3D11_VIEWPORT saved_viewports[MAX_VIEWPORTS] = {};
  ctx->RSGetViewports(&saved_viewport_count, saved_viewports);

  // ReShade dispatches bind_viewports/bind_render_targets_and_depth_stencil after the native call,
  // so replay under the saved batch target/viewport and restore the current binding afterwards.
  g_in_zprepass = true;
  ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, batch_rtvs, batch_dsv);
  ctx->RSSetViewports(batch_viewport_count, batch_viewports);
  ctx->HSSetShader(nullptr, nullptr, 0u);
  ctx->DSSetShader(nullptr, nullptr, 0u);
  ctx->GSSetShader(nullptr, nullptr, 0u);
  for (auto& draw : draws) {
    ID3D11DepthStencilState* equal_dss = ResolveEqualDss(ctx, draw.state.orig_dss);
    if (equal_dss != nullptr) {
      ApplyState(ctx, draw.state, equal_dss);
      if (draw.kind == DrawKind::DRAW_INDEXED) {
        ctx->DrawIndexedInstanced(draw.index_count, draw.instance_count, draw.first_index,
                                  draw.vertex_offset, draw.first_instance);
      } else {
        ctx->DrawIndexedInstancedIndirect(draw.args_buf, draw.args_offset);
      }
    }
    ReleaseState(&draw.state);
    if (draw.args_buf != nullptr) {
      draw.args_buf->Release();
    }
  }
  ApplyState(ctx, saved_state, saved_state.orig_dss);
  ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, saved_rtvs, saved_dsv);
  ctx->RSSetViewports(saved_viewport_count, saved_viewports);
  ctx->HSSetShader(saved_hs, nullptr, 0u);
  ctx->DSSetShader(saved_ds, nullptr, 0u);
  ctx->GSSetShader(saved_gs, nullptr, 0u);
  g_in_zprepass = false;

  ReleaseState(&saved_state);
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

inline void FlushForCommandList(reshade::api::command_list* cmd_list) {
  if (!g_has_pending.load(std::memory_order_acquire)) return;
  auto* ctx = ResolveContext(cmd_list);
  if (ctx != nullptr) {
    FlushPending(ctx);
  }
}

inline bool TryBatchDraw(reshade::api::command_list* cmd_list, PendingDraw* pending) {
  if (pending == nullptr || g_in_zprepass) return false;
  auto* ctx = ResolveContext(cmd_list);
  if (ctx == nullptr) return false;
  if (!g_enabled.load(std::memory_order_relaxed)) {
    FlushPending(ctx);
    return false;
  }
  bool classified = false;
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.active.find(cmd_list->get_native()); it != g_state.active.end()) {
      classified = it->second;
    }
  }
  if (!classified) {
    FlushPending(ctx);
    return false;
  }
  ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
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
  const auto skip_draw = [ctx]() {
    FlushPending(ctx);
    const std::unique_lock lock(g_state.mutex);
    g_state.frame.skipped += 1u;
  };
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
  ID3D11HullShader* hs = nullptr;
  ID3D11DomainShader* ds = nullptr;
  ID3D11GeometryShader* gs = nullptr;
  ctx->HSGetShader(&hs, nullptr, nullptr);
  ctx->DSGetShader(&ds, nullptr, nullptr);
  ctx->GSGetShader(&gs, nullptr, nullptr);
  const bool geometry_stages_clear = hs == nullptr && ds == nullptr && gs == nullptr;
  if (hs != nullptr) {
    hs->Release();
  }
  if (ds != nullptr) {
    ds->Release();
  }
  if (gs != nullptr) {
    gs->Release();
  }
  if (!geometry_stages_clear) {
    release_targets();
    skip_draw();
    return false;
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

  CaptureState(ctx, &pending->state);
  const bool batch_empty = !g_has_pending.load(std::memory_order_acquire);
  UINT viewport_count = 0u;
  D3D11_VIEWPORT viewports[MAX_VIEWPORTS] = {};
  if (batch_empty) {
    viewport_count = MAX_VIEWPORTS;
    ctx->RSGetViewports(&viewport_count, viewports);
  }
  g_in_zprepass = true;
  ctx->OMSetRenderTargets(0u, nullptr, dsv);
  ctx->PSSetShader(nullptr, nullptr, 0u);
  if (pending->kind == DrawKind::DRAW_INDEXED) {
    ctx->DrawIndexedInstanced(pending->index_count, pending->instance_count, pending->first_index,
                              pending->vertex_offset, pending->first_instance);
  } else {
    ctx->DrawIndexedInstancedIndirect(pending->args_buf, pending->args_offset);
  }
  ctx->PSSetShader(pending->state.ps, nullptr, 0u);
  ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
  g_in_zprepass = false;

  bool batch_full = false;
  {
    const std::unique_lock lock(g_state.mutex);
    if (g_state.pending.empty()) {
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
    }
    g_state.frame.batched += 1u;
    g_state.pending.push_back(std::move(*pending));
    batch_full = g_state.pending.size() >= MAX_BATCH;
    g_has_pending.store(true, std::memory_order_release);
  }
  release_targets();
  if (batch_full) {
    FlushPending(ctx);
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
  if (static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) == 0u) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_state.mutex);
  const bool classified = pipeline.handle != 0u
      && g_state.classified.find(pipeline.handle) != g_state.classified.end();
  g_state.active[native_key] = classified;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t /*vertex_count*/,
                   uint32_t /*instance_count*/, uint32_t /*first_vertex*/,
                   uint32_t /*first_instance*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list);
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
    FlushPending(ctx);
    return false;
  }
  auto* args_buf = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle));  // NOLINT(performance-no-int-to-ptr)
  if (args_buf == nullptr) {
    FlushPending(ctx);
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
  FlushForCommandList(cmd_list);
}

inline void OnBindViewports(reshade::api::command_list* cmd_list, uint32_t /*first*/,
                            uint32_t /*count*/, const reshade::api::viewport* /*viewports*/) {
  if (g_in_zprepass) return;
  FlushForCommandList(cmd_list);
}

inline bool OnClearRenderTargetView(reshade::api::command_list* cmd_list,
                                    reshade::api::resource_view /*rtv*/, const float* /*color*/,
                                    uint32_t /*rect_count*/, const reshade::api::rect* /*rects*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list);
  return false;
}

inline bool OnClearDepthStencilView(reshade::api::command_list* cmd_list,
                                    reshade::api::resource_view /*dsv*/, const float* /*depth*/,
                                    const uint8_t* /*stencil*/, uint32_t /*rect_count*/,
                                    const reshade::api::rect* /*rects*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list);
  return false;
}

inline bool OnCopyResource(reshade::api::command_list* cmd_list, reshade::api::resource /*source*/,
                           reshade::api::resource /*dest*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list);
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
  FlushForCommandList(cmd_list);
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t /*group_count_x*/,
                       uint32_t /*group_count_y*/, uint32_t /*group_count_z*/) {
  if (g_in_zprepass) return false;
  FlushForCommandList(cmd_list);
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

inline void OnMapBufferRegion(reshade::api::device* /*device*/, reshade::api::resource /*resource*/,
                              uint64_t /*offset*/, uint64_t /*size*/,
                              reshade::api::map_access /*access*/, void** /*data*/) {
  // Never issue D3D11 draws inside map_buffer_region (fires after Map(), while the buffer is mapped).
}

inline bool OnUpdateBufferRegion(reshade::api::device* /*device*/, const void* /*data*/,
                                 reshade::api::resource dest, uint64_t /*dest_offset*/,
                                 uint64_t /*size*/) {
  if (g_in_zprepass) return false;
  if (PendingReferencesBuffer(dest.handle)) {
    FlushPending(nullptr);
  }
  return false;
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
  FlushPending(ctx);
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
  const std::string section = std::format(
      "[zprepass]\n"
      "zprepass: {} | classified_ps={} | last_frame: batched={} flushes={} skipped={} "
      "| total: batched={}",
      (g_enabled.load(std::memory_order_relaxed) ? "on" : "off"), classified_ps, last.batched,
      last.flushes, last.skipped, total_batched);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.zprepass_section = section;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  std::vector<PendingDraw> draws;
  ID3D11RenderTargetView* batch_rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
  ID3D11DepthStencilView* batch_dsv = nullptr;
  std::vector<ID3D11DepthStencilState*> equal_states;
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
}

}  // namespace falcom_opt::zprepass
