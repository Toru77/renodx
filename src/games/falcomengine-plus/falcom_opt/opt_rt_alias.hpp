#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <include/reshade.hpp>

#include "../../../utils/hash.hpp"
#include "../../../utils/pipeline.hpp"
#include "../world/contract/dxbc_patch.hpp"
#include "../world/contract/dxbc_reflect.hpp"
#include "./opt_report.hpp"

namespace falcom_opt::rt_alias {

inline float g_enabled_setting = 1.f;
inline std::atomic<bool> g_enabled{true};

inline void SyncEnabled() {
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
}

inline constexpr uint32_t OPCODE_RET = 0x3Eu;
inline constexpr uint32_t OPCODE_SAMPLE = 0x45u;
inline constexpr uint32_t OPCODE_DCL_OUTPUT = 0x65u;
inline constexpr uint32_t OPERAND_TYPE_OUTPUT_DEPTH = 12u;
inline constexpr uint32_t SRV_SLOT_COUNT = 16u;
inline constexpr uint32_t CS_UAV_SLOT_COUNT = 8u;

struct ClassifiedPipeline {
  bool is_color_blit = false;
  uint32_t hash = 0u;
};

struct PipelineState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ClassifiedPipeline> classified;
  std::unordered_map<uint64_t, bool> active_blit;
  std::vector<uint32_t> color_blit_hashes;
};

inline PipelineState g_pipelines;

struct AliasEntry {
  ID3D11Resource* src_res = nullptr;
  ID3D11ShaderResourceView* src_srv = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

struct RedirectEntry {
  uint64_t cmd_key = 0u;
  bool compute = false;
  uint32_t slot = 0u;
  ID3D11Resource* dst_res = nullptr;
  ID3D11ShaderResourceView* alias_srv = nullptr;
  ID3D11ShaderResourceView* original_srv = nullptr;
};

struct AliasState {
  mutable std::shared_mutex mutex;
  std::unordered_map<ID3D11Resource*, AliasEntry> aliases;
  std::vector<RedirectEntry> redirects;
};

inline AliasState g_aliases;
inline std::atomic<uint32_t> g_active_alias_count{0u};

struct AliasCounters {
  uint64_t aliased = 0u;
  uint64_t redirected = 0u;
  uint64_t materialized = 0u;
  uint64_t dead_elided = 0u;
};

struct AliasCounterState {
  mutable std::shared_mutex mutex;
  AliasCounters frame;
  AliasCounters last_frame;
  AliasCounters total;
};

inline AliasCounterState g_counters;

struct RestoreSlot {
  bool compute = false;
  uint32_t slot = 0u;
  ID3D11ShaderResourceView* alias_srv = nullptr;
  ID3D11ShaderResourceView* original_srv = nullptr;
};

struct DeferredRelease {
  std::vector<ID3D11Resource*> resources;
  std::vector<ID3D11ShaderResourceView*> srvs;
};

inline ID3D11DeviceContext* GetNativeContext(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr) return nullptr;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return nullptr;
  return reinterpret_cast<ID3D11DeviceContext*>(
      static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
}

inline void ReleaseDeferred(DeferredRelease& deferred) {
  for (ID3D11Resource* resource : deferred.resources) {
    if (resource != nullptr) {
      resource->Release();
    }
  }
  deferred.resources.clear();
  for (ID3D11ShaderResourceView* srv : deferred.srvs) {
    if (srv != nullptr) {
      srv->Release();
    }
  }
  deferred.srvs.clear();
}

inline void ExecuteRestores(ID3D11DeviceContext* ctx, std::vector<RestoreSlot>& restores) {
  for (auto& restore : restores) {
    if (ctx != nullptr) {
      ID3D11ShaderResourceView* current = nullptr;
      if (restore.compute) {
        ctx->CSGetShaderResources(restore.slot, 1u, &current);
      } else {
        ctx->PSGetShaderResources(restore.slot, 1u, &current);
      }
      if (current == restore.alias_srv) {
        if (restore.compute) {
          ctx->CSSetShaderResources(restore.slot, 1u, &restore.original_srv);
        } else {
          ctx->PSSetShaderResources(restore.slot, 1u, &restore.original_srv);
        }
      }
      if (current != nullptr) {
        current->Release();
      }
    }
    if (restore.alias_srv != nullptr) {
      restore.alias_srv->Release();
    }
    if (restore.original_srv != nullptr) {
      restore.original_srv->Release();
    }
  }
  restores.clear();
}

// Caller must hold g_aliases.mutex. No COM calls are made here.
inline void DetachRedirectsForDroppedDst(ID3D11Resource* dropped_dst, uint64_t cmd_key,
                                         std::vector<RestoreSlot>& restores, DeferredRelease& deferred) {
  auto& redirects = g_aliases.redirects;
  size_t keep = 0u;
  for (size_t index = 0u; index < redirects.size(); ++index) {
    RedirectEntry& entry = redirects[index];
    if (entry.dst_res != dropped_dst) {
      if (keep != index) {
        redirects[keep] = entry;
      }
      keep += 1u;
      continue;
    }
    deferred.resources.push_back(entry.dst_res);
    if (entry.cmd_key == cmd_key) {
      restores.push_back(RestoreSlot{
          .compute = entry.compute,
          .slot = entry.slot,
          .alias_srv = entry.alias_srv,
          .original_srv = entry.original_srv,
      });
    } else {
      deferred.srvs.push_back(entry.alias_srv);
      deferred.srvs.push_back(entry.original_srv);
    }
  }
  redirects.resize(keep);
}

inline void MaterializeAliasesFromSource(reshade::api::command_list* cmd_list, ID3D11Resource* res) {
  if (res == nullptr || cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return;
  auto* ctx = GetNativeContext(cmd_list);
  if (ctx == nullptr) return;
  const uint64_t cmd_key = cmd_list->get_native();
  DeferredRelease deferred;
  std::vector<RestoreSlot> restores;
  std::vector<ID3D11Resource*> materialize_dsts;
  uint64_t materialized_count = 0u;
  {
    const std::unique_lock lock(g_aliases.mutex);
    auto& aliases = g_aliases.aliases;
    std::vector<ID3D11Resource*> source_dsts;
    for (const auto& [dst, entry] : aliases) {
      if (entry.src_res == res) {
        source_dsts.push_back(dst);
      }
    }
    for (ID3D11Resource* dst : source_dsts) {
      const auto it = aliases.find(dst);
      if (it == aliases.end()) continue;
      const AliasEntry entry = it->second;
      DetachRedirectsForDroppedDst(dst, cmd_key, restores, deferred);
      materialize_dsts.push_back(dst);
      deferred.resources.push_back(it->first);
      deferred.resources.push_back(entry.src_res);
      deferred.srvs.push_back(entry.src_srv);
      aliases.erase(it);
      materialized_count += 1u;
    }
    if (materialized_count != 0u) {
      g_active_alias_count.store(static_cast<uint32_t>(aliases.size()), std::memory_order_relaxed);
    }
  }
  for (ID3D11Resource* dst : materialize_dsts) {
    ctx->CopyResource(dst, res);
  }
  ExecuteRestores(ctx, restores);
  ReleaseDeferred(deferred);
  if (materialized_count != 0u) {
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.materialized += materialized_count;
  }
}

inline void DeadElideAlias(reshade::api::command_list* cmd_list, ID3D11Resource* res) {
  if (res == nullptr || cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return;
  auto* ctx = GetNativeContext(cmd_list);
  if (ctx == nullptr) return;
  const uint64_t cmd_key = cmd_list->get_native();
  DeferredRelease deferred;
  std::vector<RestoreSlot> restores;
  {
    const std::unique_lock lock(g_aliases.mutex);
    auto& aliases = g_aliases.aliases;
    const auto it = aliases.find(res);
    if (it == aliases.end()) return;
    const AliasEntry entry = it->second;
    DetachRedirectsForDroppedDst(res, cmd_key, restores, deferred);
    deferred.resources.push_back(it->first);
    deferred.resources.push_back(entry.src_res);
    deferred.srvs.push_back(entry.src_srv);
    aliases.erase(it);
    g_active_alias_count.store(static_cast<uint32_t>(aliases.size()), std::memory_order_relaxed);
  }
  ExecuteRestores(ctx, restores);
  ReleaseDeferred(deferred);
  const std::unique_lock lock(g_counters.mutex);
  g_counters.frame.dead_elided += 1u;
}

inline void HandleResourceWrite(reshade::api::command_list* cmd_list, ID3D11Resource* res) {
  DeadElideAlias(cmd_list, res);
  MaterializeAliasesFromSource(cmd_list, res);
}

inline void MaterializeAliasForRead(reshade::api::command_list* cmd_list, ID3D11Resource* res) {
  if (res == nullptr || cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return;
  auto* ctx = GetNativeContext(cmd_list);
  if (ctx == nullptr) return;
  const uint64_t cmd_key = cmd_list->get_native();
  DeferredRelease deferred;
  std::vector<RestoreSlot> restores;
  ID3D11Resource* dst_keep = nullptr;
  ID3D11Resource* src_keep = nullptr;
  {
    const std::unique_lock lock(g_aliases.mutex);
    auto& aliases = g_aliases.aliases;
    const auto it = aliases.find(res);
    if (it == aliases.end()) return;
    const AliasEntry entry = it->second;
    dst_keep = it->first;
    src_keep = entry.src_res;
    DetachRedirectsForDroppedDst(dst_keep, cmd_key, restores, deferred);
    deferred.resources.push_back(dst_keep);
    deferred.resources.push_back(entry.src_res);
    deferred.srvs.push_back(entry.src_srv);
    aliases.erase(it);
    g_active_alias_count.store(static_cast<uint32_t>(aliases.size()), std::memory_order_relaxed);
  }
  ctx->CopyResource(dst_keep, src_keep);
  ExecuteRestores(ctx, restores);
  ReleaseDeferred(deferred);
  {
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.materialized += 1u;
  }
}

inline void RedirectBoundShaderResources(reshade::api::command_list* cmd_list, bool compute) {
  if (cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return;
  auto* ctx = GetNativeContext(cmd_list);
  if (ctx == nullptr) return;
  const uint64_t cmd_key = cmd_list->get_native();

  struct BoundSlot {
    ID3D11ShaderResourceView* view = nullptr;
    ID3D11Resource* resource = nullptr;
    bool alias_found = false;
    bool alias_compatible = false;
    ID3D11Resource* alias_src_res = nullptr;
    ID3D11ShaderResourceView* alias_src_srv = nullptr;
  };

  std::array<ID3D11ShaderResourceView*, SRV_SLOT_COUNT> bound = {};
  if (compute) {
    ctx->CSGetShaderResources(0u, SRV_SLOT_COUNT, bound.data());
  } else {
    ctx->PSGetShaderResources(0u, SRV_SLOT_COUNT, bound.data());
  }
  std::array<BoundSlot, SRV_SLOT_COUNT> slots{};
  bool any_bound = false;
  for (uint32_t slot = 0u; slot < SRV_SLOT_COUNT; ++slot) {
    if (bound[slot] == nullptr) continue;
    any_bound = true;
    BoundSlot& entry = slots[slot];
    entry.view = bound[slot];
    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
    entry.view->GetDesc(&view_desc);
    entry.view->GetResource(&entry.resource);
    bool dim_ok = false;
    switch (view_desc.ViewDimension) {
      case D3D11_SRV_DIMENSION_TEXTURE2D:
        dim_ok = view_desc.Texture2D.MostDetailedMip == 0u
                 && (view_desc.Texture2D.MipLevels == 0u || view_desc.Texture2D.MipLevels == 1u
                     || view_desc.Texture2D.MipLevels == 0xFFFFFFFFu);
        break;
      case D3D11_SRV_DIMENSION_TEXTURE2DARRAY:
        dim_ok = view_desc.Texture2DArray.MostDetailedMip == 0u && view_desc.Texture2DArray.FirstArraySlice == 0u
                 && (view_desc.Texture2DArray.ArraySize == 1u || view_desc.Texture2DArray.ArraySize == 0xFFFFFFFFu)
                 && (view_desc.Texture2DArray.MipLevels == 0u || view_desc.Texture2DArray.MipLevels == 1u
                     || view_desc.Texture2DArray.MipLevels == 0xFFFFFFFFu);
        break;
      default:
        break;
    }
    if (entry.resource == nullptr) continue;
    const std::shared_lock lock(g_aliases.mutex);
    if (const auto it = g_aliases.aliases.find(entry.resource); it != g_aliases.aliases.end()) {
      entry.alias_found = true;
      entry.alias_src_res = it->second.src_res;
      entry.alias_src_srv = it->second.src_srv;
      entry.alias_compatible = dim_ok && view_desc.Format == it->second.format;
    }
  }
  if (!any_bound) return;

  std::vector<ID3D11Resource*> materialize_resources;
  for (uint32_t slot = 0u; slot < SRV_SLOT_COUNT; ++slot) {
    const BoundSlot& entry = slots[slot];
    if (!entry.alias_found || entry.alias_compatible) continue;
    if (std::find(materialize_resources.begin(), materialize_resources.end(), entry.resource)
        == materialize_resources.end()) {
      materialize_resources.push_back(entry.resource);
    }
  }

  std::array<bool, SRV_SLOT_COUNT> addrefed = {};
  for (uint32_t slot = 0u; slot < SRV_SLOT_COUNT; ++slot) {
    BoundSlot& entry = slots[slot];
    if (!entry.alias_found || !entry.alias_compatible) continue;
    if (std::find(materialize_resources.begin(), materialize_resources.end(), entry.resource)
        != materialize_resources.end()) {
      continue;
    }
    entry.alias_src_srv->AddRef();
    entry.resource->AddRef();
    addrefed[slot] = true;
  }

  DeferredRelease deferred;
  std::array<ID3D11ShaderResourceView*, SRV_SLOT_COUNT> to_bind = {};
  uint64_t redirected_count = 0u;
  {
    const std::unique_lock lock(g_aliases.mutex);
    auto& redirects = g_aliases.redirects;
    for (uint32_t slot = 0u; slot < SRV_SLOT_COUNT; ++slot) {
      BoundSlot& entry = slots[slot];
      if (!addrefed[slot]) continue;
      const auto it = g_aliases.aliases.find(entry.resource);
      const bool still_valid = it != g_aliases.aliases.end() && it->second.src_res == entry.alias_src_res
                               && it->second.src_srv == entry.alias_src_srv;
      if (!still_valid) continue;
      size_t keep = 0u;
      for (size_t index = 0u; index < redirects.size(); ++index) {
        RedirectEntry& redirect = redirects[index];
        if (redirect.cmd_key == cmd_key && redirect.compute == compute && redirect.slot == slot) {
          deferred.resources.push_back(redirect.dst_res);
          deferred.srvs.push_back(redirect.alias_srv);
          deferred.srvs.push_back(redirect.original_srv);
          continue;
        }
        if (keep != index) {
          redirects[keep] = redirect;
        }
        keep += 1u;
      }
      redirects.resize(keep);
      redirects.push_back(RedirectEntry{
          .cmd_key = cmd_key,
          .compute = compute,
          .slot = slot,
          .dst_res = entry.resource,
          .alias_srv = entry.alias_src_srv,
          .original_srv = entry.view,
      });
      addrefed[slot] = false;
      entry.view = nullptr;
      to_bind[slot] = entry.alias_src_srv;
      redirected_count += 1u;
    }
  }

  if (redirected_count != 0u) {
    for (uint32_t slot = 0u; slot < SRV_SLOT_COUNT; ++slot) {
      if (to_bind[slot] == nullptr) continue;
      if (compute) {
        ctx->CSSetShaderResources(slot, 1u, &to_bind[slot]);
      } else {
        ctx->PSSetShaderResources(slot, 1u, &to_bind[slot]);
      }
    }
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.redirected += redirected_count;
  }

  for (uint32_t slot = 0u; slot < SRV_SLOT_COUNT; ++slot) {
    if (addrefed[slot]) {
      deferred.resources.push_back(slots[slot].resource);
      deferred.srvs.push_back(slots[slot].alias_src_srv);
    }
    if (slots[slot].resource != nullptr) {
      deferred.resources.push_back(slots[slot].resource);
    }
    if (slots[slot].view != nullptr) {
      deferred.srvs.push_back(slots[slot].view);
    }
  }
  for (ID3D11Resource* resource : materialize_resources) {
    MaterializeAliasForRead(cmd_list, resource);
  }
  ReleaseDeferred(deferred);
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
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
  if (reflection.has_discard || !reflection.constant_buffers.empty()) return;
  uint32_t tex_srv_count = 0u;
  for (const auto& resource : reflection.resources) {
    if (resource.type == dxbc::kInputTexture) {
      tex_srv_count += 1u;
    }
  }
  if (tex_srv_count != 1u || reflection.FindResource(dxbc::kInputTexture, 0u) == nullptr) return;
  if (reflection.outputs.size() != 1u) return;
  const auto& output = reflection.outputs[0];
  if (output.semantic != "SV_Target" || output.semantic_index != 0u || output.reg != 0u) return;

  const auto* code = static_cast<const uint8_t*>(desc->code);
  dxbc::internal::Span program_span;
  if (!dxbc::internal::ProgramChunk(code, desc->code_size, &program_span)) return;
  const auto program = dxbc::Decode(program_span);
  if (!program.valid || program.instructions.size() > 16u) return;

  bool has_depth_output = false;
  uint32_t total_exec = 0u;
  uint32_t sample_count = 0u;
  uint32_t mov_count = 0u;
  uint32_t ret_count = 0u;
  for (const auto& instruction : program.instructions) {
    if (instruction.declaration) {
      if (instruction.Opcode() == OPCODE_DCL_OUTPUT && !instruction.declaration_tokens.empty()) {
        if (((instruction.declaration_tokens[0] >> 12u) & 0xFFu) == OPERAND_TYPE_OUTPUT_DEPTH) {
          has_depth_output = true;
        }
      }
      continue;
    }
    total_exec += 1u;
    switch (instruction.Opcode()) {
      case OPCODE_SAMPLE:
      case dxbc::OPCODE_SAMPLE_L:
        sample_count += 1u;
        break;
      case dxbc::OPCODE_MOV:
        mov_count += 1u;
        break;
      case OPCODE_RET:
        ret_count += 1u;
        break;
      default:
        break;
    }
  }
  if (has_depth_output || sample_count != 1u || ret_count != 1u || sample_count + mov_count + ret_count != total_exec
      || total_exec > 4u) {
    return;
  }

  const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(code, desc->code_size);
  const std::unique_lock lock(g_pipelines.mutex);
  g_pipelines.classified.insert_or_assign(info->pipeline.handle,
                                          ClassifiedPipeline{.is_color_blit = true, .hash = shader_hash});
  if (std::find(g_pipelines.color_blit_hashes.begin(), g_pipelines.color_blit_hashes.end(), shader_hash)
      == g_pipelines.color_blit_hashes.end()) {
    g_pipelines.color_blit_hashes.push_back(shader_hash);
  }
}

inline void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  (void)device;
  if (pipeline.handle == 0u) return;
  const std::unique_lock lock(g_pipelines.mutex);
  g_pipelines.classified.erase(pipeline.handle);
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (!g_enabled.load(std::memory_order_relaxed)) return;
  if (cmd_list == nullptr || static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) == 0u) {
    return;
  }
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_pipelines.mutex);
  bool is_blit = false;
  if (pipeline.handle != 0u) {
    if (const auto it = g_pipelines.classified.find(pipeline.handle); it != g_pipelines.classified.end()) {
      is_blit = it->second.is_color_blit;
    }
  }
  g_pipelines.active_blit.insert_or_assign(native_key, is_blit);
}

inline bool TryCreateAlias(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr || !g_enabled.load(std::memory_order_relaxed)) return false;
  auto* ctx = GetNativeContext(cmd_list);
  if (ctx == nullptr) return false;
  const auto release = [](IUnknown* pointer) {
    if (pointer != nullptr) {
      pointer->Release();
    }
  };

  ID3D11BlendState* blend = nullptr;
  FLOAT blend_factor[4] = {};
  UINT sample_mask = 0u;
  ID3D11DepthStencilState* dss = nullptr;
  UINT stencil_ref = 0u;
  ID3D11RasterizerState* rs = nullptr;
  ID3D11RenderTargetView* rtvs[2] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  ID3D11ShaderResourceView* srv = nullptr;
  ctx->OMGetBlendState(&blend, blend_factor, &sample_mask);
  ctx->OMGetDepthStencilState(&dss, &stencil_ref);
  ctx->RSGetState(&rs);
  ctx->OMGetRenderTargets(2u, rtvs, &dsv);
  ctx->PSGetShaderResources(0u, 1u, &srv);

  bool usable = rtvs[0] != nullptr && rtvs[1] == nullptr && srv != nullptr;
  if (usable && blend != nullptr) {
    D3D11_BLEND_DESC blend_desc = {};
    blend->GetDesc(&blend_desc);
    usable = !blend_desc.RenderTarget[0].BlendEnable
             && blend_desc.RenderTarget[0].RenderTargetWriteMask == D3D11_COLOR_WRITE_ENABLE_ALL;
  }
  if (usable && dss != nullptr) {
    D3D11_DEPTH_STENCIL_DESC ds_desc = {};
    dss->GetDesc(&ds_desc);
    usable = !ds_desc.DepthEnable && !ds_desc.StencilEnable;
  } else if (usable && dsv != nullptr) {
    // D3D11 default depth-stencil state has DepthEnable = TRUE.
    usable = false;
  }

  ID3D11Resource* src_res = nullptr;
  ID3D11Resource* dst_res = nullptr;
  D3D11_TEXTURE2D_DESC src_desc = {};
  D3D11_TEXTURE2D_DESC dst_desc = {};
  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = {};
  if (usable) {
    srv->GetResource(&src_res);
    rtvs[0]->GetResource(&dst_res);
    if (src_res == nullptr || dst_res == nullptr || src_res == dst_res) {
      usable = false;
    }
  }
  if (usable) {
    D3D11_RESOURCE_DIMENSION src_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    D3D11_RESOURCE_DIMENSION dst_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    src_res->GetType(&src_dim);
    dst_res->GetType(&dst_dim);
    if (src_dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D || dst_dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
      usable = false;
    } else {
      static_cast<ID3D11Texture2D*>(src_res)->GetDesc(&src_desc);
      static_cast<ID3D11Texture2D*>(dst_res)->GetDesc(&dst_desc);
      usable = src_desc.MipLevels == 1u && dst_desc.MipLevels == 1u && src_desc.ArraySize == 1u
               && dst_desc.ArraySize == 1u && src_desc.SampleDesc.Count == 1u && dst_desc.SampleDesc.Count == 1u
               && src_desc.Width == dst_desc.Width && src_desc.Height == dst_desc.Height
               && src_desc.Format == dst_desc.Format && (dst_desc.BindFlags & D3D11_BIND_RENDER_TARGET) != 0u;
    }
  }
  if (usable) {
    srv->GetDesc(&srv_desc);
    rtvs[0]->GetDesc(&rtv_desc);
    usable = srv_desc.Format == src_desc.Format && rtv_desc.Format == dst_desc.Format;
  }
  if (usable) {
    bool srv_dim_ok = false;
    switch (srv_desc.ViewDimension) {
      case D3D11_SRV_DIMENSION_TEXTURE2D:
        srv_dim_ok = srv_desc.Texture2D.MostDetailedMip == 0u
                     && (srv_desc.Texture2D.MipLevels == 0u || srv_desc.Texture2D.MipLevels == 1u
                         || srv_desc.Texture2D.MipLevels == 0xFFFFFFFFu);
        break;
      case D3D11_SRV_DIMENSION_TEXTURE2DARRAY:
        srv_dim_ok = srv_desc.Texture2DArray.MostDetailedMip == 0u && srv_desc.Texture2DArray.FirstArraySlice == 0u
                     && (srv_desc.Texture2DArray.ArraySize == 1u
                         || srv_desc.Texture2DArray.ArraySize == 0xFFFFFFFFu)
                     && (srv_desc.Texture2DArray.MipLevels == 0u || srv_desc.Texture2DArray.MipLevels == 1u
                         || srv_desc.Texture2DArray.MipLevels == 0xFFFFFFFFu);
        break;
      default:
        break;
    }
    bool rtv_dim_ok = false;
    switch (rtv_desc.ViewDimension) {
      case D3D11_RTV_DIMENSION_TEXTURE2D:
        rtv_dim_ok = rtv_desc.Texture2D.MipSlice == 0u;
        break;
      case D3D11_RTV_DIMENSION_TEXTURE2DARRAY:
        rtv_dim_ok = rtv_desc.Texture2DArray.MipSlice == 0u && rtv_desc.Texture2DArray.FirstArraySlice == 0u
                     && (rtv_desc.Texture2DArray.ArraySize == 1u
                         || rtv_desc.Texture2DArray.ArraySize == 0xFFFFFFFFu);
        break;
      default:
        break;
    }
    usable = srv_dim_ok && rtv_dim_ok;
  }
  if (usable) {
    UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
    ctx->RSGetViewports(&viewport_count, viewports.data());
    usable = viewport_count == 1u && viewports[0].TopLeftX == 0.f && viewports[0].TopLeftY == 0.f
             && viewports[0].Width == static_cast<float>(src_desc.Width)
             && viewports[0].Height == static_cast<float>(src_desc.Height);
  }
  if (usable) {
    bool scissor_enable = false;
    if (rs != nullptr) {
      D3D11_RASTERIZER_DESC rasterizer_desc = {};
      rs->GetDesc(&rasterizer_desc);
      scissor_enable = rasterizer_desc.ScissorEnable != FALSE;
    }
    if (scissor_enable) {
      UINT scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
      std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors = {};
      ctx->RSGetScissorRects(&scissor_count, scissors.data());
      usable = scissor_count == 1u && scissors[0].left <= 0 && scissors[0].top <= 0
               && scissors[0].right >= static_cast<LONG>(src_desc.Width)
               && scissors[0].bottom >= static_cast<LONG>(src_desc.Height);
    }
  }
  if (!usable) {
    release(blend);
    release(dss);
    release(rs);
    release(rtvs[0]);
    release(rtvs[1]);
    release(dsv);
    release(srv);
    release(src_res);
    release(dst_res);
    return false;
  }

  HandleResourceWrite(cmd_list, dst_res);

  ID3D11Resource* alias_src = src_res;
  ID3D11ShaderResourceView* alias_srv = srv;
  bool chained = false;
  {
    const std::shared_lock lock(g_aliases.mutex);
    for (uint32_t depth = 0u; depth < 8u; ++depth) {
      const auto it = g_aliases.aliases.find(alias_src);
      if (it == g_aliases.aliases.end()) break;
      alias_src = it->second.src_res;
      alias_srv = it->second.src_srv;
      chained = true;
    }
  }
  if (chained) {
    alias_src->AddRef();
    alias_srv->AddRef();
  }

  bool inserted = false;
  {
    const std::unique_lock lock(g_aliases.mutex);
    auto& aliases = g_aliases.aliases;
    if (aliases.find(dst_res) == aliases.end()) {
      aliases.emplace(dst_res, AliasEntry{
                                   .src_res = alias_src,
                                   .src_srv = alias_srv,
                                   .width = src_desc.Width,
                                   .height = src_desc.Height,
                                   .format = src_desc.Format,
                               });
      g_active_alias_count.store(static_cast<uint32_t>(aliases.size()), std::memory_order_relaxed);
      inserted = true;
    }
  }
  if (inserted) {
    if (!chained) {
      srv = nullptr;
      src_res = nullptr;
    }
    dst_res = nullptr;
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.aliased += 1u;
  } else if (chained) {
    release(alias_src);
    release(alias_srv);
  }
  release(blend);
  release(dss);
  release(rs);
  release(rtvs[0]);
  release(rtvs[1]);
  release(dsv);
  release(srv);
  release(src_res);
  release(dst_res);
  return inserted;
}

inline void ClearAllAliases(ID3D11DeviceContext* ctx) {
  DeferredRelease deferred;
  std::vector<RestoreSlot> restores;
  std::vector<std::pair<ID3D11Resource*, ID3D11Resource*>> pending_copies;
  {
    const std::unique_lock lock(g_aliases.mutex);
    auto& aliases = g_aliases.aliases;
    for (const auto& [dst, entry] : aliases) {
      if (ctx != nullptr && dst != nullptr && entry.src_res != nullptr) {
        pending_copies.emplace_back(dst, entry.src_res);
      }
      deferred.resources.push_back(dst);
      deferred.resources.push_back(entry.src_res);
      deferred.srvs.push_back(entry.src_srv);
    }
    aliases.clear();
    for (auto& redirect : g_aliases.redirects) {
      deferred.resources.push_back(redirect.dst_res);
      if (ctx != nullptr) {
        restores.push_back(RestoreSlot{
            .compute = redirect.compute,
            .slot = redirect.slot,
            .alias_srv = redirect.alias_srv,
            .original_srv = redirect.original_srv,
        });
      } else {
        deferred.srvs.push_back(redirect.alias_srv);
        deferred.srvs.push_back(redirect.original_srv);
      }
    }
    g_aliases.redirects.clear();
    g_active_alias_count.store(0u, std::memory_order_relaxed);
  }
  for (const auto& [dst, src] : pending_copies) {
    ctx->CopyResource(dst, src);
  }
  if (!pending_copies.empty()) {
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.materialized += static_cast<uint64_t>(pending_copies.size());
  }
  ExecuteRestores(ctx, restores);
  ReleaseDeferred(deferred);
}

inline void HandleComputeAliasReadsAndWrites(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return;
  auto* ctx = GetNativeContext(cmd_list);
  if (ctx == nullptr) return;
  std::array<ID3D11UnorderedAccessView*, CS_UAV_SLOT_COUNT> uavs = {};
  ctx->CSGetUnorderedAccessViews(0u, CS_UAV_SLOT_COUNT, uavs.data());
  for (ID3D11UnorderedAccessView* uav : uavs) {
    if (uav == nullptr) continue;
    ID3D11Resource* resource = nullptr;
    uav->GetResource(&resource);
    if (resource != nullptr) {
      MaterializeAliasForRead(cmd_list, resource);
      MaterializeAliasesFromSource(cmd_list, resource);
      resource->Release();
    }
    uav->Release();
  }
  RedirectBoundShaderResources(cmd_list, true);
}

inline void MaterializeBoundAliasTargets(reshade::api::command_list* cmd_list) {
  if (cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return;
  auto* ctx = GetNativeContext(cmd_list);
  if (ctx == nullptr) return;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs = {};
  ctx->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), nullptr);
  for (ID3D11RenderTargetView* rtv : rtvs) {
    if (rtv == nullptr) continue;
    ID3D11Resource* resource = nullptr;
    rtv->GetResource(&resource);
    if (resource != nullptr) {
      bool is_alias_dst = false;
      {
        const std::shared_lock lock(g_aliases.mutex);
        is_alias_dst = g_aliases.aliases.find(resource) != g_aliases.aliases.end();
      }
      if (is_alias_dst) {
        MaterializeAliasForRead(cmd_list, resource);
      }
      resource->Release();
    }
    rtv->Release();
  }
}

inline void OnBindRenderTargetsAndDepthStencil(reshade::api::command_list* cmd_list, uint32_t count,
                                               const reshade::api::resource_view* rtvs,
                                               reshade::api::resource_view dsv) {
  (void)dsv;
  if (cmd_list == nullptr || rtvs == nullptr || count == 0u
      || g_active_alias_count.load(std::memory_order_relaxed) == 0u) {
    return;
  }
  if (GetNativeContext(cmd_list) == nullptr) return;
  for (uint32_t index = 0u; index < count; ++index) {
    if (rtvs[index].handle == 0u) continue;
    auto* rtv = reinterpret_cast<ID3D11RenderTargetView*>(
        static_cast<uintptr_t>(rtvs[index].handle));  // NOLINT(performance-no-int-to-ptr)
    if (rtv == nullptr) continue;
    ID3D11Resource* resource = nullptr;
    rtv->GetResource(&resource);
    if (resource != nullptr) {
      MaterializeAliasesFromSource(cmd_list, resource);
      resource->Release();
    }
  }
}

inline bool OnClearRenderTargetView(reshade::api::command_list* cmd_list, reshade::api::resource_view rtv,
                                    const float* color, uint32_t rect_count, const reshade::api::rect* rects) {
  (void)color;
  (void)rects;
  if (cmd_list == nullptr || rtv.handle == 0u
      || g_active_alias_count.load(std::memory_order_relaxed) == 0u) {
    return false;
  }
  if (GetNativeContext(cmd_list) == nullptr) return false;
  auto* native_rtv = reinterpret_cast<ID3D11RenderTargetView*>(
      static_cast<uintptr_t>(rtv.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_rtv == nullptr) return false;
  ID3D11Resource* resource = nullptr;
  native_rtv->GetResource(&resource);
  if (resource != nullptr) {
    MaterializeAliasesFromSource(cmd_list, resource);
    if (rect_count == 0u) {
      DeadElideAlias(cmd_list, resource);
    } else {
      MaterializeAliasForRead(cmd_list, resource);
    }
    resource->Release();
  }
  return false;
}

inline bool OnCopyResource(reshade::api::command_list* cmd_list, reshade::api::resource source,
                           reshade::api::resource dest) {
  if (cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return false;
  if (GetNativeContext(cmd_list) == nullptr) return false;
  auto* src_res = reinterpret_cast<ID3D11Resource*>(
      static_cast<uintptr_t>(source.handle));  // NOLINT(performance-no-int-to-ptr)
  auto* dst_res = reinterpret_cast<ID3D11Resource*>(
      static_cast<uintptr_t>(dest.handle));  // NOLINT(performance-no-int-to-ptr)
  MaterializeAliasForRead(cmd_list, src_res);
  MaterializeAliasesFromSource(cmd_list, dst_res);
  DeadElideAlias(cmd_list, dst_res);
  return false;
}

inline bool OnCopyTextureRegion(reshade::api::command_list* cmd_list, reshade::api::resource source,
                                uint32_t source_subresource, const reshade::api::subresource_box* source_box,
                                reshade::api::resource dest, uint32_t dest_subresource,
                                const reshade::api::subresource_box* dest_box, reshade::api::filter_mode filter) {
  (void)source_subresource;
  (void)source_box;
  (void)dest_subresource;
  (void)filter;
  if (cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return false;
  if (GetNativeContext(cmd_list) == nullptr) return false;
  auto* src_res = reinterpret_cast<ID3D11Resource*>(
      static_cast<uintptr_t>(source.handle));  // NOLINT(performance-no-int-to-ptr)
  auto* dst_res = reinterpret_cast<ID3D11Resource*>(
      static_cast<uintptr_t>(dest.handle));  // NOLINT(performance-no-int-to-ptr)
  MaterializeAliasForRead(cmd_list, src_res);
  MaterializeAliasesFromSource(cmd_list, dst_res);
  if (dest_box == nullptr) {
    DeadElideAlias(cmd_list, dst_res);
  } else {
    MaterializeAliasForRead(cmd_list, dst_res);
  }
  return false;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  (void)first_vertex;
  if (cmd_list == nullptr) return false;
  if (g_enabled.load(std::memory_order_relaxed)) {
    const uint64_t native_key = cmd_list->get_native();
    bool is_blit = false;
    {
      const std::shared_lock lock(g_pipelines.mutex);
      if (const auto it = g_pipelines.active_blit.find(native_key); it != g_pipelines.active_blit.end()) {
        is_blit = it->second;
      }
    }
    if (is_blit && vertex_count > 0u && vertex_count <= 6u && instance_count == 1u && first_instance == 0u) {
      if (TryCreateAlias(cmd_list)) return true;
    }
  }
  if (g_active_alias_count.load(std::memory_order_relaxed) != 0u) {
    MaterializeBoundAliasTargets(cmd_list);
    RedirectBoundShaderResources(cmd_list, false);
  }
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  (void)first_index;
  (void)vertex_offset;
  if (cmd_list == nullptr) return false;
  if (g_enabled.load(std::memory_order_relaxed)) {
    const uint64_t native_key = cmd_list->get_native();
    bool is_blit = false;
    {
      const std::shared_lock lock(g_pipelines.mutex);
      if (const auto it = g_pipelines.active_blit.find(native_key); it != g_pipelines.active_blit.end()) {
        is_blit = it->second;
      }
    }
    if (is_blit && index_count > 0u && index_count <= 6u && instance_count == 1u && first_instance == 0u) {
      if (TryCreateAlias(cmd_list)) return true;
    }
  }
  if (g_active_alias_count.load(std::memory_order_relaxed) != 0u) {
    MaterializeBoundAliasTargets(cmd_list);
    RedirectBoundShaderResources(cmd_list, false);
  }
  return false;
}

inline bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t group_count_x, uint32_t group_count_y,
                       uint32_t group_count_z) {
  (void)group_count_x;
  (void)group_count_y;
  (void)group_count_z;
  HandleComputeAliasReadsAndWrites(cmd_list);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t draw_count,
                                     uint32_t stride) {
  (void)buffer;
  (void)offset;
  (void)draw_count;
  (void)stride;
  if (cmd_list == nullptr || g_active_alias_count.load(std::memory_order_relaxed) == 0u) return false;
  if (type == reshade::api::indirect_command::dispatch) {
    HandleComputeAliasReadsAndWrites(cmd_list);
  } else {
    MaterializeBoundAliasTargets(cmd_list);
    RedirectBoundShaderResources(cmd_list, false);
  }
  return false;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain,
                      const reshade::api::rect* source_rect, const reshade::api::rect* dest_rect,
                      uint32_t dirty_rect_count, const reshade::api::rect* dirty_rects) {
  (void)swapchain;
  (void)source_rect;
  (void)dest_rect;
  (void)dirty_rect_count;
  (void)dirty_rects;
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
  const auto resolve_context = [](reshade::api::command_queue* command_queue) -> ID3D11DeviceContext* {
    if (command_queue == nullptr) return nullptr;
    auto* device = command_queue->get_device();
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return nullptr;
    auto* immediate = command_queue->get_immediate_command_list();
    if (immediate == nullptr) return nullptr;
    return reinterpret_cast<ID3D11DeviceContext*>(
        static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
  };
  ClearAllAliases(resolve_context(queue));

  AliasCounters last;
  AliasCounters total;
  {
    const std::unique_lock lock(g_counters.mutex);
    g_counters.last_frame = g_counters.frame;
    g_counters.total.aliased += g_counters.frame.aliased;
    g_counters.total.redirected += g_counters.frame.redirected;
    g_counters.total.materialized += g_counters.frame.materialized;
    g_counters.total.dead_elided += g_counters.frame.dead_elided;
    g_counters.frame = AliasCounters{};
    last = g_counters.last_frame;
    total = g_counters.total;
  }
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  uint32_t classified_ps = 0u;
  {
    const std::shared_lock lock(g_pipelines.mutex);
    classified_ps = static_cast<uint32_t>(g_pipelines.color_blit_hashes.size());
  }
  const std::string section = std::format(
      "[rt_alias]\n"
      "rt_alias: {} | classified_ps={} | last_frame: aliased={} redirected={} materialized={} dead_elided={} | "
      "total: aliased={} materialized={}",
      (g_enabled.load(std::memory_order_relaxed) ? "on" : "off"), classified_ps, last.aliased, last.redirected,
      last.materialized, last.dead_elided, total.aliased, total.materialized);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.rt_alias_section = section;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  ClearAllAliases(nullptr);
  {
    const std::unique_lock lock(g_pipelines.mutex);
    g_pipelines.classified.clear();
    g_pipelines.active_blit.clear();
    g_pipelines.color_blit_hashes.clear();
  }
  {
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame = AliasCounters{};
    g_counters.last_frame = AliasCounters{};
    g_counters.total = AliasCounters{};
  }
}

}  // namespace falcom_opt::rt_alias
