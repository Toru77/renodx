#pragma once

#include <Windows.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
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
#include "../world/contract/dxbc_patch.hpp"
#include "../world/contract/dxbc_reflect.hpp"
#include "./opt_report.hpp"

namespace falcom_opt::hw_copies {

inline float g_enabled_setting = 1.f;
inline std::atomic<bool> g_enabled{true};

inline void SyncEnabled() {
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
}

enum class CopyShaderKind : uint8_t {
  NONE = 0u,
  COLOR_BLIT = 1u,          // 1-sample t0 -> o0, no CB, no discard, no math
  DEPTH_COPY = 2u,          // 1-sample t0 -> oDepth, no o0, no CB, no discard, no math
  DEPTH_ONLY_NO_COLOR = 3u, // writes oDepth, zero o0..o7 color outputs (e.g. shadow tile stitch)
};

inline constexpr uint32_t OPCODE_RET = 0x3Eu;
inline constexpr uint32_t OPCODE_SAMPLE = 0x45u;
inline constexpr uint32_t OPCODE_DCL_OUTPUT = 0x65u;
inline constexpr uint32_t OPERAND_TYPE_OUTPUT_DEPTH = 12u;

struct ClassifiedPipeline {
  CopyShaderKind kind = CopyShaderKind::NONE;
  uint32_t hash = 0u;
};

struct PipelineState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ClassifiedPipeline> classified;
  std::unordered_map<uint64_t, CopyShaderKind> active;
  std::vector<uint32_t> color_blit_hashes;
  std::vector<uint32_t> depth_copy_hashes;
  std::vector<uint32_t> depth_only_hashes;
};

inline PipelineState g_pipelines;

struct DepthCopyEntry {
  ID3D11Resource* dst = nullptr;
  uint32_t dst_sub = 0u;
  ID3D11Resource* src = nullptr;
  uint32_t src_sub = 0u;
};

struct DepthCopyState {
  mutable std::shared_mutex mutex;
  std::vector<DepthCopyEntry> entries;
};

inline DepthCopyState g_depth_copy_cache;
inline std::atomic<bool> g_has_depth_copy_entries{false};

struct CopyCounters {
  uint64_t color_converted = 0u;
  uint64_t color_fallback = 0u;
  uint64_t color_fallback_blend = 0u;
  uint64_t color_fallback_depth = 0u;
  uint64_t color_fallback_vp = 0u;
  uint64_t color_fallback_fmt = 0u;
  uint64_t color_fallback_non_rt = 0u;
  uint64_t color_fallback_other = 0u;
  uint64_t depth_converted = 0u;
  uint64_t depth_skipped_noop = 0u;
  uint64_t depth_fallback = 0u;
  uint64_t depth_only_rtv_unbound = 0u;
};

struct OptCopyStats {
  mutable std::shared_mutex mutex;
  CopyCounters frame;
  CopyCounters last_frame;
  CopyCounters total;
};

inline OptCopyStats g_copy_stats;

enum class ColorFallback : uint8_t {
  NONE = 0u,
  BLEND = 1u,
  DEPTH = 2u,
  VP = 3u,
  FMT = 4u,
  NON_RT = 5u,
  OTHER = 6u,
};

inline void InvalidateDepthCopyResource(ID3D11Resource* resource) {
  if (resource == nullptr || !g_has_depth_copy_entries.load(std::memory_order_relaxed)) return;
  const std::unique_lock lock(g_depth_copy_cache.mutex);
  auto& entries = g_depth_copy_cache.entries;
  std::erase_if(entries, [resource](const DepthCopyEntry& entry) {
    return entry.src == resource || entry.dst == resource;
  });
  g_has_depth_copy_entries.store(!entries.empty(), std::memory_order_relaxed);
}

inline void InvalidateDepthAfterDraw(reshade::api::command_list* cmd_list) {
  if (!g_has_depth_copy_entries.load(std::memory_order_relaxed)) return;
  if (cmd_list == nullptr) return;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context == nullptr) return;
  ID3D11DepthStencilView* dsv = nullptr;
  context->OMGetRenderTargets(0u, nullptr, &dsv);
  if (dsv == nullptr) return;
  ID3D11DepthStencilState* dss = nullptr;
  UINT stencil_ref = 0u;
  context->OMGetDepthStencilState(&dss, &stencil_ref);
  D3D11_DEPTH_STENCIL_DESC dss_desc = {};
  if (dss != nullptr) dss->GetDesc(&dss_desc);
  const bool writes_depth = dss == nullptr || (dss_desc.DepthEnable != FALSE && dss_desc.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO);
  ID3D11Resource* dsv_res = nullptr;
  dsv->GetResource(&dsv_res);
  dsv->Release();
  if (dss != nullptr) dss->Release();
  if (writes_depth && dsv_res != nullptr) InvalidateDepthCopyResource(dsv_res);
  if (dsv_res != nullptr) dsv_res->Release();
}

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
  const auto* code = static_cast<const uint8_t*>(desc->code);
  dxbc::internal::Span program_span;
  if (!dxbc::internal::ProgramChunk(code, desc->code_size, &program_span)) return;
  const auto program = dxbc::Decode(program_span);
  if (!program.valid) return;

  bool has_color_output = false;
  bool has_depth_output = false;
  uint32_t total_exec = 0u;
  uint32_t sample_count = 0u;
  uint32_t mov_count = 0u;
  uint32_t ret_count = 0u;
  for (const auto& instruction : program.instructions) {
    if (instruction.declaration) {
      if (instruction.Opcode() != OPCODE_DCL_OUTPUT || instruction.declaration_tokens.empty()) continue;
      const uint32_t type = (instruction.declaration_tokens[0] >> 12u) & 0xFFu;
      if (type == dxbc::OPERAND_TYPE_OUTPUT) has_color_output = true;
      if (type == OPERAND_TYPE_OUTPUT_DEPTH) has_depth_output = true;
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
  for (const auto& output : reflection.outputs) {
    if (output.semantic == "SV_Target") has_color_output = true;
    if (output.semantic == "SV_Depth") has_depth_output = true;
  }
  uint32_t tex_srv_count = 0u;
  for (const auto& resource : reflection.resources) {
    if (resource.type == dxbc::kInputTexture) tex_srv_count += 1u;
  }
  const bool has_t0 = reflection.FindResource(dxbc::kInputTexture, 0u) != nullptr;
  CopyShaderKind kind = CopyShaderKind::NONE;
  const bool only_sample_mov_ret = (sample_count + mov_count + ret_count == total_exec);
  if (!reflection.has_discard && reflection.constant_buffers.empty() && tex_srv_count == 1u && has_t0
      && has_color_output && !has_depth_output && reflection.outputs.size() == 1u && sample_count == 1u
      && ret_count == 1u && only_sample_mov_ret && total_exec <= 4u) {
    kind = CopyShaderKind::COLOR_BLIT;
  } else if (!reflection.has_discard && reflection.constant_buffers.empty() && tex_srv_count == 1u && has_t0
             && !has_color_output && has_depth_output && sample_count == 1u && ret_count == 1u
             && only_sample_mov_ret && total_exec <= 6u) {
    kind = CopyShaderKind::DEPTH_COPY;
  } else if (!has_color_output && has_depth_output) {
    kind = CopyShaderKind::DEPTH_ONLY_NO_COLOR;
  }
  if (kind == CopyShaderKind::NONE) return;
  const uint32_t shader_hash = renodx::utils::hash::ComputeCRC32(code, desc->code_size);
  const std::unique_lock lock(g_pipelines.mutex);
  g_pipelines.classified.insert_or_assign(info->pipeline.handle,
                                          ClassifiedPipeline{.kind = kind, .hash = shader_hash});
  std::vector<uint32_t>* hashes = &g_pipelines.depth_only_hashes;
  if (kind == CopyShaderKind::COLOR_BLIT) {
    hashes = &g_pipelines.color_blit_hashes;
  } else if (kind == CopyShaderKind::DEPTH_COPY) {
    hashes = &g_pipelines.depth_copy_hashes;
  }
  if (std::find(hashes->begin(), hashes->end(), shader_hash) == hashes->end()) hashes->push_back(shader_hash);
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
  if (cmd_list == nullptr
      || static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) == 0u) {
    return;
  }
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_pipelines.mutex);
  CopyShaderKind kind = CopyShaderKind::NONE;
  if (pipeline.handle != 0u) {
    if (const auto it = g_pipelines.classified.find(pipeline.handle); it != g_pipelines.classified.end()) {
      kind = it->second.kind;
    }
  }
  g_pipelines.active.insert_or_assign(native_key, kind);
}

inline void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  (void)device;
  if (!g_has_depth_copy_entries.load(std::memory_order_relaxed) || resource.handle == 0u) return;
  auto* native = reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(resource.handle));  // NOLINT(performance-no-int-to-ptr)
  InvalidateDepthCopyResource(native);
}

inline bool OnClearDepthStencilView(reshade::api::command_list* cmd_list, reshade::api::resource_view dsv,
                                    const float* depth, const uint8_t* stencil, uint32_t rect_count,
                                    const reshade::api::rect* rects) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  (void)cmd_list;
  (void)depth;
  (void)stencil;
  (void)rect_count;
  (void)rects;
  if (!g_has_depth_copy_entries.load(std::memory_order_relaxed) || dsv.handle == 0u) return false;
  auto* native_dsv = reinterpret_cast<ID3D11DepthStencilView*>(static_cast<uintptr_t>(dsv.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_dsv == nullptr) return false;
  ID3D11Resource* resource = nullptr;
  native_dsv->GetResource(&resource);
  if (resource != nullptr) {
    InvalidateDepthCopyResource(resource);
    resource->Release();
  }
  return false;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  (void)first_instance;
  if (cmd_list == nullptr) return false;
  const uint64_t native_key = cmd_list->get_native();
  CopyShaderKind kind = CopyShaderKind::NONE;
  {
    const std::shared_lock lock(g_pipelines.mutex);
    if (const auto it = g_pipelines.active.find(native_key); it != g_pipelines.active.end()) {
      kind = it->second;
    }
  }
  if (kind == CopyShaderKind::NONE) {
    InvalidateDepthAfterDraw(cmd_list);
    return false;
  }
  if (vertex_count > 6u || instance_count > 1u) {
    InvalidateDepthAfterDraw(cmd_list);
    return false;
  }
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_key));  // NOLINT(performance-no-int-to-ptr)
  if (ctx == nullptr) return false;

  const auto release = [](IUnknown* pointer) {
    if (pointer != nullptr) pointer->Release();
  };
  const auto viewport_covers = [ctx](ID3D11RasterizerState* rasterizer, uint32_t width, uint32_t height) {
    UINT viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
    ctx->RSGetViewports(&viewport_count, viewports.data());
    if (viewport_count != 1u) return false;
    const auto& viewport = viewports[0];
    if (viewport.TopLeftX != 0.f || viewport.TopLeftY != 0.f || viewport.Width != static_cast<float>(width)
        || viewport.Height != static_cast<float>(height)) {
      return false;
    }
    D3D11_RASTERIZER_DESC rasterizer_desc = {};
    if (rasterizer != nullptr) rasterizer->GetDesc(&rasterizer_desc);
    if (!rasterizer_desc.ScissorEnable) return true;
    UINT scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors = {};
    ctx->RSGetScissorRects(&scissor_count, scissors.data());
    if (scissor_count != 1u) return false;
    const auto& scissor = scissors[0];
    return scissor.left <= 0 && scissor.top <= 0 && scissor.right >= static_cast<LONG>(width)
           && scissor.bottom >= static_cast<LONG>(height);
  };

  switch (kind) {
    case CopyShaderKind::COLOR_BLIT: {
      ID3D11BlendState* blend = nullptr;
      FLOAT blend_factor[4] = {};
      UINT sample_mask = 0u;
      ID3D11DepthStencilState* dss = nullptr;
      UINT stencil_ref = 0u;
      ID3D11RasterizerState* rs = nullptr;
      ID3D11RenderTargetView* rtvs[2] = {};
      ID3D11DepthStencilView* dsv = nullptr;
      ID3D11ShaderResourceView* srv = nullptr;
      ID3D11Resource* src_res = nullptr;
      ID3D11Resource* dst_res = nullptr;

      ctx->OMGetBlendState(&blend, blend_factor, &sample_mask);
      ctx->OMGetDepthStencilState(&dss, &stencil_ref);
      ctx->RSGetState(&rs);
      ctx->OMGetRenderTargets(2u, rtvs, &dsv);
      ctx->PSGetShaderResources(0u, 1u, &srv);

      ColorFallback reason = ColorFallback::NONE;
      if (blend != nullptr) {
        D3D11_BLEND_DESC blend_desc = {};
        blend->GetDesc(&blend_desc);
        if (blend_desc.RenderTarget[0].BlendEnable
            || blend_desc.RenderTarget[0].RenderTargetWriteMask != D3D11_COLOR_WRITE_ENABLE_ALL) {
          reason = ColorFallback::BLEND;
        }
      }
      if (reason == ColorFallback::NONE) {
        if (dss != nullptr) {
          D3D11_DEPTH_STENCIL_DESC ds_desc = {};
          dss->GetDesc(&ds_desc);
          if (ds_desc.DepthEnable || ds_desc.StencilEnable) reason = ColorFallback::DEPTH;
        } else if (dsv != nullptr) {
          // D3D11 default depth-stencil state has DepthEnable = TRUE.
          reason = ColorFallback::DEPTH;
        }
      }
      if (reason == ColorFallback::NONE && (rtvs[0] == nullptr || rtvs[1] != nullptr || srv == nullptr)) {
        reason = ColorFallback::OTHER;
      }
      if (reason == ColorFallback::NONE) {
        srv->GetResource(&src_res);
        rtvs[0]->GetResource(&dst_res);
        if (src_res == nullptr || dst_res == nullptr) {
          reason = ColorFallback::NON_RT;
        }
      }
      D3D11_TEXTURE2D_DESC src_desc = {};
      D3D11_TEXTURE2D_DESC dst_desc = {};
      if (reason == ColorFallback::NONE) {
        D3D11_RESOURCE_DIMENSION src_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        D3D11_RESOURCE_DIMENSION dst_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        src_res->GetType(&src_dim);
        dst_res->GetType(&dst_dim);
        if (src_dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D || dst_dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D
            || src_res == dst_res) {
          reason = ColorFallback::NON_RT;
        } else {
          static_cast<ID3D11Texture2D*>(src_res)->GetDesc(&src_desc);
          static_cast<ID3D11Texture2D*>(dst_res)->GetDesc(&dst_desc);
          if (src_desc.Format != dst_desc.Format || src_desc.SampleDesc.Count != dst_desc.SampleDesc.Count) {
            reason = ColorFallback::FMT;
          } else if ((src_desc.BindFlags & D3D11_BIND_RENDER_TARGET) == 0u) {
            reason = ColorFallback::NON_RT;
          }
        }
      }
      uint32_t src_sub = 0u;
      uint32_t dst_sub = 0u;
      uint32_t mip_w = 0u;
      uint32_t mip_h = 0u;
      if (reason == ColorFallback::NONE) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
        srv->GetDesc(&srv_desc);
        D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = {};
        rtvs[0]->GetDesc(&rtv_desc);
        uint32_t src_mip = 0u;
        uint32_t src_slice = 0u;
        uint32_t dst_mip = 0u;
        uint32_t dst_slice = 0u;
        bool views_ok = false;
        switch (srv_desc.ViewDimension) {
          case D3D11_SRV_DIMENSION_TEXTURE2D:
            src_mip = srv_desc.Texture2D.MostDetailedMip;
            views_ok = true;
            break;
          case D3D11_SRV_DIMENSION_TEXTURE2DARRAY:
            src_mip = srv_desc.Texture2DArray.MostDetailedMip;
            src_slice = srv_desc.Texture2DArray.FirstArraySlice;
            views_ok = true;
            break;
          default:
            break;
        }
        if (views_ok) {
          views_ok = false;
          switch (rtv_desc.ViewDimension) {
            case D3D11_RTV_DIMENSION_TEXTURE2D:
              dst_mip = rtv_desc.Texture2D.MipSlice;
              views_ok = true;
              break;
            case D3D11_RTV_DIMENSION_TEXTURE2DARRAY:
              dst_mip = rtv_desc.Texture2DArray.MipSlice;
              dst_slice = rtv_desc.Texture2DArray.FirstArraySlice;
              views_ok = true;
              break;
            default:
              break;
          }
        }
        if (!views_ok || src_mip >= src_desc.MipLevels || dst_mip >= dst_desc.MipLevels
            || src_slice >= src_desc.ArraySize || dst_slice >= dst_desc.ArraySize) {
          reason = ColorFallback::OTHER;
        } else {
          src_sub = src_mip + src_slice * src_desc.MipLevels;
          dst_sub = dst_mip + dst_slice * dst_desc.MipLevels;
          const uint32_t src_w = std::max(1u, src_desc.Width >> src_mip);
          const uint32_t src_h = std::max(1u, src_desc.Height >> src_mip);
          const uint32_t dst_w = std::max(1u, dst_desc.Width >> dst_mip);
          const uint32_t dst_h = std::max(1u, dst_desc.Height >> dst_mip);
          if (src_w != dst_w || src_h != dst_h) {
            reason = ColorFallback::FMT;
          } else {
            mip_w = src_w;
            mip_h = src_h;
          }
        }
      }
      if (reason == ColorFallback::NONE && !viewport_covers(rs, mip_w, mip_h)) reason = ColorFallback::VP;
      const bool applied = reason == ColorFallback::NONE;
      if (applied) {
        ctx->CopySubresourceRegion(dst_res, dst_sub, 0u, 0u, 0u, src_res, src_sub, nullptr);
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
      {
        const std::unique_lock lock(g_copy_stats.mutex);
        if (applied) {
          g_copy_stats.frame.color_converted += 1u;
        } else {
          g_copy_stats.frame.color_fallback += 1u;
          switch (reason) {
            case ColorFallback::BLEND: g_copy_stats.frame.color_fallback_blend += 1u; break;
            case ColorFallback::DEPTH: g_copy_stats.frame.color_fallback_depth += 1u; break;
            case ColorFallback::VP: g_copy_stats.frame.color_fallback_vp += 1u; break;
            case ColorFallback::FMT: g_copy_stats.frame.color_fallback_fmt += 1u; break;
            case ColorFallback::NON_RT: g_copy_stats.frame.color_fallback_non_rt += 1u; break;
            case ColorFallback::OTHER: g_copy_stats.frame.color_fallback_other += 1u; break;
            case ColorFallback::NONE: break;
          }
        }
      }
      return applied;
    }
    case CopyShaderKind::DEPTH_COPY: {
      ID3D11DepthStencilState* dss = nullptr;
      UINT stencil_ref = 0u;
      ID3D11RasterizerState* rs = nullptr;
      ID3D11DepthStencilView* dsv = nullptr;
      ID3D11ShaderResourceView* srv = nullptr;
      ID3D11Resource* src_res = nullptr;
      ID3D11Resource* dst_res = nullptr;

      ctx->OMGetDepthStencilState(&dss, &stencil_ref);
      ctx->RSGetState(&rs);
      ctx->OMGetRenderTargets(0u, nullptr, &dsv);
      ctx->PSGetShaderResources(0u, 1u, &srv);
      if (srv != nullptr) srv->GetResource(&src_res);
      if (dsv != nullptr) dsv->GetResource(&dst_res);

      bool usable = true;
      if (dss == nullptr) {
        usable = false;
      } else {
        D3D11_DEPTH_STENCIL_DESC ds_desc = {};
        dss->GetDesc(&ds_desc);
        if (!ds_desc.DepthEnable || ds_desc.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ALL
            || ds_desc.DepthFunc != D3D11_COMPARISON_ALWAYS || ds_desc.StencilEnable) {
          usable = false;
        }
      }
      D3D11_TEXTURE2D_DESC src_desc = {};
      D3D11_TEXTURE2D_DESC dst_desc = {};
      if (usable) {
        if (src_res == nullptr || dst_res == nullptr) {
          usable = false;
        } else {
          D3D11_RESOURCE_DIMENSION src_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
          D3D11_RESOURCE_DIMENSION dst_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
          src_res->GetType(&src_dim);
          dst_res->GetType(&dst_dim);
          if (src_dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D || dst_dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D
              || src_res == dst_res) {
            usable = false;
          } else {
            static_cast<ID3D11Texture2D*>(src_res)->GetDesc(&src_desc);
            static_cast<ID3D11Texture2D*>(dst_res)->GetDesc(&dst_desc);
            if (src_desc.Format != dst_desc.Format || src_desc.SampleDesc.Count != dst_desc.SampleDesc.Count) {
              usable = false;
            }
          }
        }
      }
      uint32_t src_sub = 0u;
      uint32_t dst_sub = 0u;
      if (usable) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
        srv->GetDesc(&srv_desc);
        D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc = {};
        dsv->GetDesc(&dsv_desc);
        uint32_t src_mip = 0u;
        uint32_t src_slice = 0u;
        uint32_t dst_mip = 0u;
        uint32_t dst_slice = 0u;
        bool views_ok = false;
        switch (srv_desc.ViewDimension) {
          case D3D11_SRV_DIMENSION_TEXTURE2D:
            src_mip = srv_desc.Texture2D.MostDetailedMip;
            views_ok = true;
            break;
          case D3D11_SRV_DIMENSION_TEXTURE2DARRAY:
            src_mip = srv_desc.Texture2DArray.MostDetailedMip;
            src_slice = srv_desc.Texture2DArray.FirstArraySlice;
            views_ok = true;
            break;
          default:
            break;
        }
        if (views_ok) {
          views_ok = false;
          switch (dsv_desc.ViewDimension) {
            case D3D11_DSV_DIMENSION_TEXTURE2D:
              dst_mip = dsv_desc.Texture2D.MipSlice;
              views_ok = true;
              break;
            case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
              dst_mip = dsv_desc.Texture2DArray.MipSlice;
              dst_slice = dsv_desc.Texture2DArray.FirstArraySlice;
              views_ok = true;
              break;
            default:
              break;
          }
        }
        if (!views_ok || src_mip >= src_desc.MipLevels || dst_mip >= dst_desc.MipLevels
            || src_slice >= src_desc.ArraySize || dst_slice >= dst_desc.ArraySize) {
          usable = false;
        } else {
          src_sub = src_mip + src_slice * src_desc.MipLevels;
          dst_sub = dst_mip + dst_slice * dst_desc.MipLevels;
          const uint32_t src_w = std::max(1u, src_desc.Width >> src_mip);
          const uint32_t src_h = std::max(1u, src_desc.Height >> src_mip);
          const uint32_t dst_w = std::max(1u, dst_desc.Width >> dst_mip);
          const uint32_t dst_h = std::max(1u, dst_desc.Height >> dst_mip);
          if (src_w != dst_w || src_h != dst_h || !viewport_covers(rs, src_w, src_h)) {
            usable = false;
          }
        }
      }
      if (usable) {
        bool already_copied = false;
        {
          const std::shared_lock lock(g_depth_copy_cache.mutex);
          for (const auto& entry : g_depth_copy_cache.entries) {
            if (entry.dst == dst_res && entry.dst_sub == dst_sub && entry.src == src_res
                && entry.src_sub == src_sub) {
              already_copied = true;
              break;
            }
          }
        }
        if (already_copied) {
          release(dss);
          release(rs);
          release(dsv);
          release(srv);
          release(src_res);
          release(dst_res);
          {
            const std::unique_lock lock(g_copy_stats.mutex);
            g_copy_stats.frame.depth_skipped_noop += 1u;
          }
          return true;
        }
        ctx->CopySubresourceRegion(dst_res, dst_sub, 0u, 0u, 0u, src_res, src_sub, nullptr);
        {
          const std::unique_lock lock(g_depth_copy_cache.mutex);
          auto& entries = g_depth_copy_cache.entries;
          std::erase_if(entries, [dst_res, dst_sub](const DepthCopyEntry& entry) {
            return (entry.dst == dst_res && entry.dst_sub == dst_sub)
                || (entry.src == dst_res && entry.src_sub == dst_sub);
          });
          entries.push_back(DepthCopyEntry{.dst = dst_res, .dst_sub = dst_sub, .src = src_res, .src_sub = src_sub});
          g_has_depth_copy_entries.store(true, std::memory_order_relaxed);
        }
        release(dss);
        release(rs);
        release(dsv);
        release(srv);
        release(src_res);
        release(dst_res);
        {
          const std::unique_lock lock(g_copy_stats.mutex);
          g_copy_stats.frame.depth_converted += 1u;
        }
        return true;
      }
      InvalidateDepthCopyResource(dst_res);
      release(dss);
      release(rs);
      release(dsv);
      release(srv);
      release(src_res);
      release(dst_res);
      {
        const std::unique_lock lock(g_copy_stats.mutex);
        g_copy_stats.frame.depth_fallback += 1u;
      }
      return false;
    }
    case CopyShaderKind::DEPTH_ONLY_NO_COLOR: {
      ID3D11RenderTargetView* rtvs[2] = {};
      ID3D11DepthStencilView* dsv = nullptr;
      ctx->OMGetRenderTargets(2u, rtvs, &dsv);
      if (rtvs[0] != nullptr && rtvs[1] == nullptr && dsv != nullptr) {
        ctx->OMSetRenderTargets(0u, nullptr, dsv);
        ctx->Draw(vertex_count, first_vertex);
        ctx->OMSetRenderTargets(1u, &rtvs[0], dsv);
        ID3D11Resource* dsv_res = nullptr;
        dsv->GetResource(&dsv_res);
        release(rtvs[0]);
        release(dsv);
        if (dsv_res != nullptr) {
          InvalidateDepthCopyResource(dsv_res);
          release(dsv_res);
        }
        {
          const std::unique_lock lock(g_copy_stats.mutex);
          g_copy_stats.frame.depth_only_rtv_unbound += 1u;
        }
        return true;
      }
      ID3D11Resource* dsv_res = nullptr;
      if (dsv != nullptr) dsv->GetResource(&dsv_res);
      release(rtvs[0]);
      release(rtvs[1]);
      release(dsv);
      if (dsv_res != nullptr) {
        InvalidateDepthCopyResource(dsv_res);
        release(dsv_res);
      }
      return false;
    }
    default:
      return false;
  }
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  (void)index_count;
  (void)instance_count;
  (void)first_index;
  (void)vertex_offset;
  (void)first_instance;
  InvalidateDepthAfterDraw(cmd_list);
  return false;
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t draw_count,
                                     uint32_t stride) {
  if (!g_enabled.load(std::memory_order_relaxed)) return false;
  (void)type;
  (void)buffer;
  (void)offset;
  (void)draw_count;
  (void)stride;
  InvalidateDepthAfterDraw(cmd_list);
  return false;
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  g_enabled.store(g_enabled_setting >= 0.5f, std::memory_order_relaxed);
  {
    const std::unique_lock lock(g_depth_copy_cache.mutex);
    g_depth_copy_cache.entries.clear();
    g_has_depth_copy_entries.store(false, std::memory_order_relaxed);
  }
  CopyCounters last_frame;
  CopyCounters total;
  {
    const std::unique_lock lock(g_copy_stats.mutex);
    auto& stats = g_copy_stats;
    stats.last_frame = stats.frame;
    stats.total.color_converted += stats.frame.color_converted;
    stats.total.color_fallback += stats.frame.color_fallback;
    stats.total.color_fallback_blend += stats.frame.color_fallback_blend;
    stats.total.color_fallback_depth += stats.frame.color_fallback_depth;
    stats.total.color_fallback_vp += stats.frame.color_fallback_vp;
    stats.total.color_fallback_fmt += stats.frame.color_fallback_fmt;
    stats.total.color_fallback_non_rt += stats.frame.color_fallback_non_rt;
    stats.total.color_fallback_other += stats.frame.color_fallback_other;
    stats.total.depth_converted += stats.frame.depth_converted;
    stats.total.depth_skipped_noop += stats.frame.depth_skipped_noop;
    stats.total.depth_fallback += stats.frame.depth_fallback;
    stats.total.depth_only_rtv_unbound += stats.frame.depth_only_rtv_unbound;
    stats.frame = CopyCounters{};
    last_frame = stats.last_frame;
    total = stats.total;
  }
  if (falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) {
    std::vector<uint32_t> color_hashes;
    std::vector<uint32_t> depth_hashes;
    std::vector<uint32_t> depth_only_hashes;
    {
      const std::shared_lock lock(g_pipelines.mutex);
      color_hashes = g_pipelines.color_blit_hashes;
      depth_hashes = g_pipelines.depth_copy_hashes;
      depth_only_hashes = g_pipelines.depth_only_hashes;
    }
    const auto format_hashes = [](const std::vector<uint32_t>& hashes) {
      std::string text;
      for (const uint32_t hash : hashes) {
        if (!text.empty()) text += ", ";
        text += std::format("0x{:08X}", hash);
      }
      return text;
    };
    const std::string section = std::format(
        "hardware_copies: {}\n"
        "classified_ps: color_blit={} [{}], depth_copy={} [{}], depth_only={} [{}]\n"
        "last_frame: color_converted={} color_fallback={} (blend={} depth={} vp={} fmt={} non_rt={} other={}) "
        "depth_converted={} depth_skipped_noop={} depth_fallback={} depth_only_rtv_unbound={}\n"
        "total: color_converted={} depth_converted={} depth_skipped_noop={} depth_only_rtv_unbound={}",
        (g_enabled.load(std::memory_order_relaxed) ? "on" : "off"), color_hashes.size(),
        format_hashes(color_hashes), depth_hashes.size(), format_hashes(depth_hashes), depth_only_hashes.size(),
        format_hashes(depth_only_hashes), last_frame.color_converted, last_frame.color_fallback,
        last_frame.color_fallback_blend, last_frame.color_fallback_depth, last_frame.color_fallback_vp,
        last_frame.color_fallback_fmt, last_frame.color_fallback_non_rt, last_frame.color_fallback_other,
        last_frame.depth_converted, last_frame.depth_skipped_noop, last_frame.depth_fallback,
        last_frame.depth_only_rtv_unbound, total.color_converted, total.depth_converted,
        total.depth_skipped_noop, total.depth_only_rtv_unbound);
    const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
    falcom_opt::g_opt_snapshot.hw_copies_section = section;
  }
}

}  // namespace falcom_opt::hw_copies
