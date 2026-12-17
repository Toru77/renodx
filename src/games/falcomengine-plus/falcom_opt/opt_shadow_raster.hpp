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
#include "./opt_shadow_timeslice.hpp"

namespace falcom_opt::shadow_raster {

inline float g_mode_setting = 2.f;
inline std::atomic<uint32_t> g_mode{2u};

inline void SyncMode() {
  g_mode.store(static_cast<uint32_t>(std::clamp(g_mode_setting, 0.f, 2.f) + 0.5f), std::memory_order_relaxed);
}

enum class ShadowPsKind : uint8_t {
  NONE = 0u,
  DITHER_ONLY_DUMMY_COLOR = 1u,
  ALPHA_TEST_DUMMY_COLOR = 2u,
};

struct ShadowPipelineEntry {
  bool shadow_vs = false;
  ShadowPsKind ps_kind = ShadowPsKind::NONE;
};

struct ActiveShaders {
  bool shadow_vs = false;
  ShadowPsKind ps_kind = ShadowPsKind::NONE;
};

struct ShadowRasterState {
  mutable std::shared_mutex mutex;
  std::unordered_map<uint64_t, ShadowPipelineEntry> classified;
  std::unordered_map<uint64_t, ActiveShaders> active;
  std::vector<uint32_t> dither_only_hashes;
  std::vector<uint32_t> alpha_test_hashes;
};

inline ShadowRasterState g_state;

struct ShadowCounters {
  uint64_t ps_nulled = 0u;
  uint64_t rtv_only_unbound = 0u;
  uint64_t non_target_skipped = 0u;
};

struct ShadowCounterState {
  mutable std::shared_mutex mutex;
  ShadowCounters frame;
  ShadowCounters last_frame;
  ShadowCounters total;
};

inline ShadowCounterState g_counters;

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  namespace dxbc = falcom_world::dxbc;
  bool shadow_vs = false;
  ShadowPsKind ps_kind = ShadowPsKind::NONE;
  uint32_t ps_hash = 0u;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    const bool is_vertex = subobject.type == reshade::api::pipeline_subobject_type::vertex_shader;
    const bool is_pixel = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader;
    if ((!is_vertex && !is_pixel) || subobject.count == 0u || subobject.data == nullptr) continue;
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const auto reflection = dxbc::Parse(desc->code, desc->code_size);
    if (!reflection.valid) continue;
    if (is_vertex) {
      if (reflection.program_type == 0xFFFEu
          && (reflection.FindConstantBuffer("cb_shadow", dxbc::kInputCBuffer) != nullptr
              || reflection.UsesVariable("shadowViewProj_g"))) {
        shadow_vs = true;
      }
      continue;
    }
    if (reflection.program_type != 0xFFFFu || !reflection.has_discard) continue;
    bool has_depth_output = false;
    for (const auto& output : reflection.outputs) {
      if (output.semantic == "SV_Depth") {
        has_depth_output = true;
      }
    }
    if (has_depth_output || reflection.outputs.size() != 1u) continue;
    if (reflection.outputs[0].semantic != "SV_Target" || reflection.outputs[0].semantic_index != 0u
        || reflection.outputs[0].reg != 0u) {
      continue;
    }
    uint32_t tex_srv_count = 0u;
    for (const auto& resource : reflection.resources) {
      if (resource.type == dxbc::kInputTexture) {
        tex_srv_count += 1u;
      }
    }
    if (tex_srv_count == 0u) {
      ps_kind = ShadowPsKind::DITHER_ONLY_DUMMY_COLOR;
    } else {
      ps_kind = ShadowPsKind::ALPHA_TEST_DUMMY_COLOR;
    }
    ps_hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(desc->code), desc->code_size);
  }
  if (!shadow_vs && ps_kind == ShadowPsKind::NONE) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.classified.insert_or_assign(info->pipeline.handle,
                                      ShadowPipelineEntry{.shadow_vs = shadow_vs, .ps_kind = ps_kind});
  if (ps_kind == ShadowPsKind::DITHER_ONLY_DUMMY_COLOR) {
    if (std::find(g_state.dither_only_hashes.begin(), g_state.dither_only_hashes.end(), ps_hash)
        == g_state.dither_only_hashes.end()) {
      g_state.dither_only_hashes.push_back(ps_hash);
    }
  } else if (ps_kind == ShadowPsKind::ALPHA_TEST_DUMMY_COLOR) {
    if (std::find(g_state.alpha_test_hashes.begin(), g_state.alpha_test_hashes.end(), ps_hash)
        == g_state.alpha_test_hashes.end()) {
      g_state.alpha_test_hashes.push_back(ps_hash);
    }
  }
}

inline void OnDestroyPipeline(reshade::api::device* /*device*/, reshade::api::pipeline pipeline) {
  if (pipeline.handle == 0u) return;
  const std::unique_lock lock(g_state.mutex);
  g_state.classified.erase(pipeline.handle);
}

inline void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage stages,
                           reshade::api::pipeline pipeline) {
  if (g_mode.load(std::memory_order_relaxed) == 0u) return;
  if (cmd_list == nullptr) return;
  const bool bind_vertex = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::vertex_shader) != 0u;
  const bool bind_pixel = static_cast<uint32_t>(stages & reshade::api::pipeline_stage::pixel_shader) != 0u;
  if (!bind_vertex && !bind_pixel) return;
  const uint64_t native_key = cmd_list->get_native();
  const std::unique_lock lock(g_state.mutex);
  auto& active = g_state.active[native_key];
  const auto it = g_state.classified.find(pipeline.handle);
  if (bind_vertex) {
    active.shadow_vs = (it != g_state.classified.end()) ? it->second.shadow_vs : false;
  }
  if (bind_pixel) {
    active.ps_kind = (it != g_state.classified.end()) ? it->second.ps_kind : ShadowPsKind::NONE;
  }
}

template <typename IssueDraw>
inline bool ApplyShadowDraw(reshade::api::command_list* cmd_list, uint32_t mode, IssueDraw&& issue_draw) {
  if (falcom_opt::shadow_timeslice::ShouldSkipCurrentDraw(false)) return true;
  if (cmd_list == nullptr) return false;
  const uint64_t native_key = cmd_list->get_native();
  ActiveShaders active{};
  {
    const std::shared_lock lock(g_state.mutex);
    if (const auto it = g_state.active.find(native_key); it != g_state.active.end()) active = it->second;
  }
  if (active.ps_kind == ShadowPsKind::NONE && !active.shadow_vs) return false;
  auto* device = cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return false;
  auto* ctx = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(native_key));  // NOLINT(performance-no-int-to-ptr)
  if (ctx == nullptr) return false;

  ID3D11RenderTargetView* rtvs[2] = {};
  ID3D11DepthStencilView* dsv = nullptr;
  ctx->OMGetRenderTargets(2u, rtvs, &dsv);
  ID3D11Resource* dsv_res = nullptr;
  ID3D11Resource* rtv_res = nullptr;
  if (dsv != nullptr) {
    dsv->GetResource(&dsv_res);
  }
  if (rtvs[0] != nullptr) {
    rtvs[0]->GetResource(&rtv_res);
  }

  bool target_ok = false;
  if (dsv != nullptr && rtvs[0] != nullptr && rtvs[1] == nullptr && dsv_res != nullptr && rtv_res != nullptr) {
    D3D11_RESOURCE_DIMENSION dsv_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    D3D11_RESOURCE_DIMENSION rtv_dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    dsv_res->GetType(&dsv_dim);
    rtv_res->GetType(&rtv_dim);
    if (dsv_dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D && rtv_dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
      D3D11_TEXTURE2D_DESC dsv_desc = {};
      D3D11_TEXTURE2D_DESC rtv_desc = {};
      static_cast<ID3D11Texture2D*>(dsv_res)->GetDesc(&dsv_desc);
      static_cast<ID3D11Texture2D*>(rtv_res)->GetDesc(&rtv_desc);
      target_ok = dsv_desc.Width == dsv_desc.Height && dsv_desc.Width >= 1024u
          && rtv_desc.Width == dsv_desc.Width && rtv_desc.Height == dsv_desc.Height
          && rtv_desc.Format == DXGI_FORMAT_R8_UNORM;
    }
  }
  const auto release = [](IUnknown* pointer) {
    if (pointer != nullptr) {
      pointer->Release();
    }
  };
  if (!target_ok) {
    release(dsv_res);
    release(rtv_res);
    release(rtvs[0]);
    release(rtvs[1]);
    release(dsv);
    const std::unique_lock lock(g_counters.mutex);
    g_counters.frame.non_target_skipped += 1u;
    return false;
  }

  const bool null_ps = (mode == 2u) && (active.ps_kind == ShadowPsKind::DITHER_ONLY_DUMMY_COLOR);
  ID3D11PixelShader* prev_ps = nullptr;
  if (null_ps) {
    ctx->PSGetShader(&prev_ps, nullptr, nullptr);
  }
  ctx->OMSetRenderTargets(0u, nullptr, dsv);
  if (null_ps) {
    ctx->PSSetShader(nullptr, nullptr, 0u);
  }
  issue_draw(ctx);
  if (null_ps) {
    ctx->PSSetShader(prev_ps, nullptr, 0u);
    release(prev_ps);
  }
  ctx->OMSetRenderTargets(1u, &rtvs[0], dsv);
  release(dsv_res);
  release(rtv_res);
  release(rtvs[0]);
  release(rtvs[1]);
  release(dsv);
  {
    const std::unique_lock lock(g_counters.mutex);
    if (null_ps) {
      g_counters.frame.ps_nulled += 1u;
    } else {
      g_counters.frame.rtv_only_unbound += 1u;
    }
  }
  return true;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  const uint32_t mode = g_mode.load(std::memory_order_relaxed);
  if (mode == 0u) return false;
  return ApplyShadowDraw(cmd_list, mode, [=](ID3D11DeviceContext* ctx) {
    if (instance_count == 1u && first_instance == 0u) {
      ctx->Draw(vertex_count, first_vertex);
    } else {
      ctx->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance);
    }
  });
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  const uint32_t mode = g_mode.load(std::memory_order_relaxed);
  if (mode == 0u) return false;
  return ApplyShadowDraw(cmd_list, mode, [=](ID3D11DeviceContext* ctx) {
    ctx->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
  });
}

inline bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                                     reshade::api::resource buffer, uint64_t offset, uint32_t /*draw_count*/,
                                     uint32_t /*stride*/) {
  const uint32_t mode = g_mode.load(std::memory_order_relaxed);
  if (mode == 0u) return false;
  if (type != reshade::api::indirect_command::draw && type != reshade::api::indirect_command::draw_indexed) {
    return false;
  }
  auto* native_buffer = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle));  // NOLINT(performance-no-int-to-ptr)
  if (native_buffer == nullptr) return false;
  return ApplyShadowDraw(cmd_list, mode, [=](ID3D11DeviceContext* ctx) {
    if (type == reshade::api::indirect_command::draw_indexed) {
      ctx->DrawIndexedInstancedIndirect(native_buffer, static_cast<UINT>(offset));
    } else {
      ctx->DrawInstancedIndirect(native_buffer, static_cast<UINT>(offset));
    }
  });
}

inline void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  SyncMode();
  ShadowCounters last_frame;
  ShadowCounters total;
  {
    const std::unique_lock lock(g_counters.mutex);
    auto& stats = g_counters;
    stats.last_frame = stats.frame;
    stats.total.ps_nulled += stats.frame.ps_nulled;
    stats.total.rtv_only_unbound += stats.frame.rtv_only_unbound;
    stats.total.non_target_skipped += stats.frame.non_target_skipped;
    stats.frame = ShadowCounters{};
    last_frame = stats.last_frame;
    total = stats.total;
  }
  if (!falcom_opt::g_diag_enabled.load(std::memory_order_relaxed)) return;
  std::vector<uint32_t> dither_hashes;
  std::vector<uint32_t> alpha_hashes;
  {
    const std::shared_lock lock(g_state.mutex);
    dither_hashes = g_state.dither_only_hashes;
    alpha_hashes = g_state.alpha_test_hashes;
  }
  const auto format_hashes = [](const std::vector<uint32_t>& hashes) {
    std::string text;
    for (const uint32_t hash : hashes) {
      if (!text.empty()) {
        text += ", ";
      }
      text += std::format("0x{:08X}", hash);
    }
    return text;
  };
  const uint32_t mode = g_mode.load(std::memory_order_relaxed);
  const char* mode_text = "off";
  if (mode == 2u) {
    mode_text = "depth_only_ps_null";
  } else if (mode == 1u) {
    mode_text = "strip_dummy_rtv";
  }
  const std::string section = std::format(
      "[shadow_raster]\n"
      "shadow_raster_mode: {}\n"
      "classified_shadow_ps: dither_only={} [{}], alpha_test={} [{}]\n"
      "last_frame: ps_nulled={} rtv_only_unbound={} non_target_skipped={}\n"
      "total: ps_nulled={} rtv_only_unbound={}",
      mode_text, dither_hashes.size(), format_hashes(dither_hashes), alpha_hashes.size(),
      format_hashes(alpha_hashes), last_frame.ps_nulled, last_frame.rtv_only_unbound,
      last_frame.non_target_skipped, total.ps_nulled, total.rtv_only_unbound);
  const std::unique_lock lock(falcom_opt::g_opt_snapshot.mutex);
  falcom_opt::g_opt_snapshot.shadow_opt_section = section;
}

}  // namespace falcom_opt::shadow_raster
