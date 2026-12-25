#pragma once

// Unified D3D11 immediate-context draw observer for falcomengine-plus.
// Registers one ReShade draw hook set (draw, draw_indexed, draw_or_dispatch_indirect) shared by Extended Shadows,
// WRV Report, and WRV Backend, lazily querying shader pipelines, pixel-shader hash, RTVs/DSV, and IA buffers once
// per draw call so multiple active consumers reuse the same queried state instead of repeating D3D11 calls.

#include <d3d11.h>
#include <include/reshade.hpp>

#include <array>
#include <cstdint>

#include "../../../utils/shader.hpp"
#include "../../../utils/state.hpp"

namespace falcom_capture {

enum class ObservedDrawKind : uint8_t {
  DIRECT,
  INDEXED,
  INDIRECT,
  INDEXED_INDIRECT,
};

struct ObservedDrawCall {
  ObservedDrawKind kind = ObservedDrawKind::DIRECT;
  uint32_t count = 0u;
  uint32_t instance_count = 0u;
  uint32_t first = 0u;
  int32_t vertex_offset = 0;
  uint32_t first_instance = 0u;
  ID3D11Buffer* arguments = nullptr;
  uint32_t arguments_offset = 0u;
  uint32_t indirect_draw_count = 0u;

  bool IsIndexed() const {
    return kind == ObservedDrawKind::INDEXED || kind == ObservedDrawKind::INDEXED_INDIRECT;
  }

  bool IsIndirect() const {
    return kind == ObservedDrawKind::INDIRECT || kind == ObservedDrawKind::INDEXED_INDIRECT;
  }
};

struct ObservedDraw {
  reshade::api::command_list* cmd_list = nullptr;
  ID3D11DeviceContext* context = nullptr;
  bool is_d3d11_immediate = false;
  ObservedDrawCall call = {};

  bool shaders_queried = false;
  uint64_t vertex_pipeline = 0u;
  uint64_t pixel_pipeline = 0u;

  bool ps_hash_queried = false;
  uint32_t ps_hash = 0u;

  bool om_queried = false;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs = {};
  ID3D11DepthStencilView* dsv = nullptr;
  UINT rtv_count = 0u;
  UINT rtv_slot_count = 0u;

  bool ia_queried = false;
  uint64_t vertex_buffer = 0u;
  UINT vertex_stride = 0u;
  UINT vertex_offset = 0u;
  uint64_t index_buffer = 0u;
  DXGI_FORMAT index_format = DXGI_FORMAT_UNKNOWN;
  UINT index_offset = 0u;

  ObservedDraw(reshade::api::command_list* in_cmd_list, const ObservedDrawCall& in_call)
      : cmd_list(in_cmd_list), call(in_call) {
    if (cmd_list == nullptr) return;
    if (auto* device = cmd_list->get_device();
        device != nullptr && device->get_api() == reshade::api::device_api::d3d11) {
      context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
      is_d3d11_immediate = (context != nullptr && context->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE);
    }
  }

  ObservedDraw(const ObservedDraw&) = delete;
  ObservedDraw& operator=(const ObservedDraw&) = delete;
  ObservedDraw(ObservedDraw&&) = delete;
  ObservedDraw& operator=(ObservedDraw&&) = delete;

  ~ObservedDraw() {
    if (!om_queried) return;
    for (auto* rtv : rtvs) {
      if (rtv != nullptr) {
        rtv->Release();
      }
    }
    if (dsv != nullptr) {
      dsv->Release();
    }
  }

  void EnsureShaderPipelines() {
    if (shaders_queried || cmd_list == nullptr) return;
    shaders_queried = true;
    if (auto* shader_state = renodx::utils::shader::GetCurrentState(cmd_list); shader_state != nullptr) {
      vertex_pipeline = shader_state->stage_states[renodx::utils::shader::VERTEX_INDEX].pipeline.handle;
      pixel_pipeline = shader_state->stage_states[renodx::utils::shader::PIXEL_INDEX].pipeline.handle;
    }
  }

  uint32_t EnsurePixelShaderHash() {
    if (!ps_hash_queried && cmd_list != nullptr) {
      ps_hash_queried = true;
      ps_hash = renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader);
    }
    return ps_hash;
  }

  void EnsureRenderTargets() {
    if (om_queried || context == nullptr) return;
    om_queried = true;
    context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs.data(), &dsv);
    for (UINT index = 0u; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
      if (rtvs[index] != nullptr) {
        rtv_count += 1u;
        rtv_slot_count = index + 1u;
      }
    }
  }

  void EnsureIaBuffers() {
    if (ia_queried || context == nullptr) return;
    ia_queried = true;
    ID3D11Buffer* vb = nullptr;
    context->IAGetVertexBuffers(0u, 1u, &vb, &vertex_stride, &vertex_offset);
    vertex_buffer = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(vb));
    if (vb != nullptr) {
      vb->Release();
    }
    if (call.IsIndexed()) {
      ID3D11Buffer* ib = nullptr;
      context->IAGetIndexBuffer(&ib, &index_format, &index_offset);
      index_buffer = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ib));
      if (ib != nullptr) {
        ib->Release();
      }
    }
  }
};

using DrawConsumerFn = void (*)(ObservedDraw* draw);
using IndirectDispatchFn = void (*)(reshade::api::command_list* cmd_list);

struct DrawConsumers {
  DrawConsumerFn ext_shadows = nullptr;
  DrawConsumerFn wrv_report = nullptr;
  DrawConsumerFn wrv_backend = nullptr;
  IndirectDispatchFn wrv_report_indirect_dispatch = nullptr;
};

namespace internal {

inline DrawConsumers g_draw_consumers = {};

inline void DispatchObservedDraw(reshade::api::command_list* cmd_list, const ObservedDrawCall& call) {
  ObservedDraw observed(cmd_list, call);
  if (g_draw_consumers.ext_shadows != nullptr) {
    g_draw_consumers.ext_shadows(&observed);
  }
  if (g_draw_consumers.wrv_report != nullptr) {
    g_draw_consumers.wrv_report(&observed);
  }
  if (g_draw_consumers.wrv_backend != nullptr) {
    g_draw_consumers.wrv_backend(&observed);
  }
}

}  // namespace internal

inline void SetDrawConsumers(const DrawConsumers& consumers) {
  internal::g_draw_consumers = consumers;
}

inline bool OnDraw(
    reshade::api::command_list* cmd_list,
    uint32_t vertex_count,
    uint32_t instance_count,
    uint32_t first_vertex,
    uint32_t first_instance) {
  internal::DispatchObservedDraw(
      cmd_list,
      ObservedDrawCall{
          .kind = ObservedDrawKind::DIRECT,
          .count = vertex_count,
          .instance_count = instance_count,
          .first = first_vertex,
          .first_instance = first_instance,
      });
  return false;
}

inline bool OnDrawIndexed(
    reshade::api::command_list* cmd_list,
    uint32_t index_count,
    uint32_t instance_count,
    uint32_t first_index,
    int32_t vertex_offset,
    uint32_t first_instance) {
  internal::DispatchObservedDraw(
      cmd_list,
      ObservedDrawCall{
          .kind = ObservedDrawKind::INDEXED,
          .count = index_count,
          .instance_count = instance_count,
          .first = first_index,
          .vertex_offset = vertex_offset,
          .first_instance = first_instance,
      });
  return false;
}

inline bool OnDrawOrDispatchIndirect(
    reshade::api::command_list* cmd_list,
    reshade::api::indirect_command type,
    reshade::api::resource buffer,
    uint64_t offset,
    uint32_t draw_count,
    uint32_t stride) {
  (void)stride;
  if (type == reshade::api::indirect_command::draw || type == reshade::api::indirect_command::draw_indexed) {
    internal::DispatchObservedDraw(
        cmd_list,
        ObservedDrawCall{
            .kind = (type == reshade::api::indirect_command::draw_indexed
                         ? ObservedDrawKind::INDEXED_INDIRECT
                         : ObservedDrawKind::INDIRECT),
            .arguments = reinterpret_cast<ID3D11Buffer*>(static_cast<uintptr_t>(buffer.handle)),  // NOLINT(performance-no-int-to-ptr)
            .arguments_offset = static_cast<uint32_t>(offset),
            .indirect_draw_count = draw_count,
        });
  } else if (type == reshade::api::indirect_command::dispatch
             && internal::g_draw_consumers.wrv_report_indirect_dispatch != nullptr) {
    internal::g_draw_consumers.wrv_report_indirect_dispatch(cmd_list);
  }
  return false;
}

}  // namespace falcom_capture
