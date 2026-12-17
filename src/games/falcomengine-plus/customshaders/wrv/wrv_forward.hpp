#pragma once

// WRV M4.1: pure-D3D11 forward t17 reflection export targets, u7 export binding and opaque draw-state capture.

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <format>
#include <limits>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <type_traits>

#include <include/reshade.hpp>

#include "../../../../utils/command_action.hpp"
#include "../../../../utils/shader.hpp"
#include "../../world/contract/shader_contract.hpp"
#include "../../world/contract/shader_registry.hpp"
#include "../../world/pt/pt_state.hpp"
#include "./wrv_report.hpp"
#include "./wrv_types.hpp"

namespace falcom_wrv {

inline constexpr uint32_t kForwardMaxDraws = 128u;

struct WrvForwardTarget {
  ID3D11Texture2D* texture = nullptr;
  ID3D11ShaderResourceView* srv = nullptr;
  ID3D11UnorderedAccessView* uav = nullptr;
};

struct WrvForwardDraw {
  bool indexed = false;
  uint32_t count = 0u;
  uint32_t first = 0u;
  uint32_t vertex_offset = 0u;
  uint32_t instance_count = 0u;
  uint32_t first_instance = 0u;
  ID3D11VertexShader* vertex_shader = nullptr;
  ID3D11PixelShader* pixel_shader = nullptr;
  ID3D11InputLayout* input_layout = nullptr;
  D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  std::array<ID3D11Buffer*, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> vertex_buffers = {};
  std::array<UINT, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> vertex_strides = {};
  std::array<UINT, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> vertex_offsets = {};
  ID3D11Buffer* index_buffer = nullptr;
  DXGI_FORMAT index_format = DXGI_FORMAT_UNKNOWN;
  UINT index_offset = 0u;
  ID3D11RasterizerState* rasterizer = nullptr;
  UINT viewport_count = 0u;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports = {};
  UINT scissor_count = 0u;
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors = {};
  std::array<std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT>, 2> constant_buffers = {};
  std::array<std::array<UINT, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT>, 2> constant_first = {};
  std::array<std::array<UINT, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT>, 2> constant_count = {};
  std::array<std::array<ID3D11ShaderResourceView*, falcom_world::contract::kForwardEnvMaxSrvSlot>, 2>
      shader_resources = {};
  std::array<std::array<ID3D11SamplerState*, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT>, 2> samplers = {};
  ID3D11RenderTargetView* rtv0 = nullptr;
  ID3D11DepthStencilView* dsv = nullptr;
  DXGI_FORMAT color_format = DXGI_FORMAT_UNKNOWN;
  uint32_t color_width = 0u;
  uint32_t color_height = 0u;
};

struct WrvForwardState {
  WrvForwardTarget lod_transparent = {};
  WrvForwardTarget lod_opaque = {};
  WrvForwardTarget frr_glass = {};
  WrvForwardTarget frr_char = {};
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint64_t bytes = 0u;
  uint64_t stats_frame = std::numeric_limits<uint64_t>::max();
  uint32_t glass_exports = 0u;
  uint32_t opaque_exports = 0u;
  uint32_t glass_traced = 0u;
  uint32_t char_replayed = 0u;
  uint32_t dyn_vox_draws = 0u;
  uint32_t tier2_albedo_hits = 0u;
  std::string reason = "none";
  uint64_t lod_transparent_clear_frame = std::numeric_limits<uint64_t>::max();
  uint64_t lod_opaque_clear_frame = std::numeric_limits<uint64_t>::max();
  std::array<WrvForwardDraw, kForwardMaxDraws> draws = {};
  uint32_t draw_count = 0u;
  ID3D11DeviceContext1* context1 = nullptr;
};

inline WrvForwardState g_forward;

template <typename T>
inline void ReleaseForwardRef(T** object) {
  if (object != nullptr && *object != nullptr) {
    (*object)->Release();
    *object = nullptr;
  }
}

inline void ReleaseForwardTarget(WrvForwardTarget* target) {
  if (target == nullptr) return;
  ReleaseForwardRef(&target->uav);
  ReleaseForwardRef(&target->srv);
  ReleaseForwardRef(&target->texture);
}

inline void ReleaseForwardDraw(WrvForwardDraw* draw) {
  if (draw == nullptr) return;
  ReleaseForwardRef(&draw->vertex_shader);
  ReleaseForwardRef(&draw->pixel_shader);
  ReleaseForwardRef(&draw->input_layout);
  for (auto*& buffer : draw->vertex_buffers) ReleaseForwardRef(&buffer);
  ReleaseForwardRef(&draw->index_buffer);
  ReleaseForwardRef(&draw->rasterizer);
  for (auto& stage : draw->constant_buffers) {
    for (auto*& buffer : stage) ReleaseForwardRef(&buffer);
  }
  for (auto& stage : draw->shader_resources) {
    for (auto*& view : stage) ReleaseForwardRef(&view);
  }
  for (auto& stage : draw->samplers) {
    for (auto*& sampler : stage) ReleaseForwardRef(&sampler);
  }
  ReleaseForwardRef(&draw->rtv0);
  ReleaseForwardRef(&draw->dsv);
  *draw = {};
}

inline void ClearForwardDraws() {
  for (uint32_t index = 0u; index < g_forward.draw_count; ++index) {
    ReleaseForwardDraw(&g_forward.draws[index]);
  }
  g_forward.draw_count = 0u;
}

inline void ReleaseForwardResources() {
  for (auto& draw : g_forward.draws) ReleaseForwardDraw(&draw);
  g_forward.draw_count = 0u;
  ReleaseForwardTarget(&g_forward.lod_transparent);
  ReleaseForwardTarget(&g_forward.lod_opaque);
  ReleaseForwardTarget(&g_forward.frr_glass);
  ReleaseForwardTarget(&g_forward.frr_char);
  ReleaseForwardRef(&g_forward.context1);
  g_forward.width = 0u;
  g_forward.height = 0u;
  g_forward.bytes = 0u;
  g_forward.stats_frame = std::numeric_limits<uint64_t>::max();
  g_forward.glass_exports = 0u;
  g_forward.opaque_exports = 0u;
  g_forward.glass_traced = 0u;
  g_forward.char_replayed = 0u;
  g_forward.dyn_vox_draws = 0u;
  g_forward.tier2_albedo_hits = 0u;
  g_forward.lod_transparent_clear_frame = std::numeric_limits<uint64_t>::max();
  g_forward.lod_opaque_clear_frame = std::numeric_limits<uint64_t>::max();
  g_forward.reason = "none";
}

inline bool CreateForwardTarget(ID3D11Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                                WrvForwardTarget* target) {
  if (target == nullptr) return false;
  const D3D11_TEXTURE2D_DESC desc = {
      .Width = width,
      .Height = height,
      .MipLevels = 1u,
      .ArraySize = 1u,
      .Format = format,
      .SampleDesc = {.Count = 1u, .Quality = 0u},
      .Usage = D3D11_USAGE_DEFAULT,
      .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
  };
  HRESULT result = device->CreateTexture2D(&desc, nullptr, &target->texture);
  if (SUCCEEDED(result)) result = device->CreateShaderResourceView(target->texture, nullptr, &target->srv);
  if (SUCCEEDED(result)) result = device->CreateUnorderedAccessView(target->texture, nullptr, &target->uav);
  if (FAILED(result)) {
    ReleaseForwardTarget(target);
    return false;
  }
  return true;
}

inline bool EnsureForwardResources(ID3D11Device* device, uint32_t width, uint32_t height) {
  if (g_forward.width == width && g_forward.height == height && g_forward.lod_transparent.texture != nullptr) {
    return true;
  }
  ReleaseForwardResources();
  if (device == nullptr || width == 0u || height == 0u) return false;
  if (!CreateForwardTarget(device, width, height, DXGI_FORMAT_R32_UINT, &g_forward.lod_transparent)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R32_UINT, &g_forward.lod_opaque)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &g_forward.frr_glass)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &g_forward.frr_char)) {
    ReleaseForwardResources();
    return false;
  }
  g_forward.width = width;
  g_forward.height = height;
  g_forward.bytes = static_cast<uint64_t>(width) * height * (4u + 4u + 8u + 8u);
  return true;
}

struct WrvForwardDrawCallback {
  template <typename Arguments>
  renodx::utils::command_action::CallbackResult<renodx::utils::command_action::CommandContext<Arguments>>
  Record(renodx::utils::command_action::CommandContext<Arguments>& context) const {
    if (context.cmd_list == nullptr) return {};
    if (!WrvActive() || falcom_world::pt::PtRequested() || g_refl_forward < 0.5f) return {};
    const uint32_t mode = WrvForwardMode();
    if (mode == 0u) return {};
    auto* const device_api = context.cmd_list->get_device();
    if (device_api == nullptr || device_api->get_api() != reshade::api::device_api::d3d11) return {};
    auto* const ctx = reinterpret_cast<ID3D11DeviceContext*>(
        static_cast<uintptr_t>(context.cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
    if (ctx == nullptr || ctx->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return {};

    auto* const shader_state = renodx::utils::shader::GetCurrentState(context.cmd_list);
    if (shader_state == nullptr) return {};
    const falcom_world::contract::ShaderTraits traits = falcom_world::contract::LookupPixelTraits(
        shader_state->stage_states[renodx::utils::shader::PIXEL_INDEX].pipeline.handle);
    if ((traits.flags & falcom_world::contract::kTraitForwardEnv) == 0u) return {};
    const uint64_t frame = internal::g_render.frame;
    if (g_forward.stats_frame != frame) {
      ClearForwardDraws();
      g_forward.glass_exports = 0u;
      g_forward.opaque_exports = 0u;
      g_forward.glass_traced = 0u;
      g_forward.char_replayed = 0u;
      g_forward.dyn_vox_draws = 0u;
      g_forward.tier2_albedo_hits = 0u;
      g_forward.reason = "none";
      g_forward.stats_frame = frame;
    }
    bool patched = false;
    {
      auto& registry = falcom_world::contract::Registry();
      std::shared_lock lock(registry.mutex);
      const auto status = registry.forward_env_patch.find(traits.hash);
      if (status != registry.forward_env_patch.end()) {
        patched = std::string_view(status->second).starts_with("patched");
      }
    }
    if (!patched) {
      if (g_forward.glass_exports == 0u && g_forward.opaque_exports == 0u) {
        g_forward.reason = "not_patched";
      }
      return {};
    }

    Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
    FLOAT blend_factor[4] = {};
    UINT sample_mask = 0u;
    ctx->OMGetBlendState(blend.GetAddressOf(), blend_factor, &sample_mask);
    bool blended = false;
    if (blend) {
      D3D11_BLEND_DESC blend_desc = {};
      blend->GetDesc(&blend_desc);
      blended = blend_desc.RenderTarget[0].BlendEnable != FALSE;
    }
    if (!blended && mode < 2u) return {};

    const uint32_t internal_w = internal::g_render.depth_w;
    const uint32_t internal_h = internal::g_render.depth_h;
    if (internal_w == 0u || internal_h == 0u) return {};

    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uavs[D3D11_PS_CS_UAV_REGISTER_COUNT];
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth;
    {
      ID3D11RenderTargetView* rtv_handles[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11UnorderedAccessView* uav_handles[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
      ID3D11DepthStencilView* depth_handle = nullptr;
      ctx->OMGetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv_handles, &depth_handle,
                                                     0u, D3D11_PS_CS_UAV_REGISTER_COUNT, uav_handles);
      for (uint32_t index = 0u; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
        rtvs[index].Attach(rtv_handles[index]);
      }
      for (uint32_t index = 0u; index < D3D11_PS_CS_UAV_REGISTER_COUNT; ++index) {
        uavs[index].Attach(uav_handles[index]);
      }
      depth.Attach(depth_handle);
    }
    uint32_t target_count = 0u;
    for (uint32_t index = 0u; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
      if (rtvs[index]) target_count = index + 1u;
    }
    if (target_count > falcom_world::contract::kForwardEnvLodSlot || !rtvs[0]) {
      if (g_forward.glass_exports == 0u && g_forward.opaque_exports == 0u) {
        g_forward.reason = "targets";
      }
      return {};
    }
    for (const auto& uav : uavs) {
      if (uav) {
        if (g_forward.glass_exports == 0u && g_forward.opaque_exports == 0u) {
          g_forward.reason = "uav";
        }
        return {};
      }
    }
    Microsoft::WRL::ComPtr<ID3D11Resource> rt0_resource;
    rtvs[0]->GetResource(rt0_resource.GetAddressOf());
    Microsoft::WRL::ComPtr<ID3D11Texture2D> rt0_texture;
    if (rt0_resource) rt0_resource.As(&rt0_texture);
    D3D11_TEXTURE2D_DESC rt0_desc = {};
    if (rt0_texture) rt0_texture->GetDesc(&rt0_desc);
    if (rt0_desc.Width != internal_w || rt0_desc.Height != internal_h) {
      if (g_forward.glass_exports == 0u && g_forward.opaque_exports == 0u) {
        g_forward.reason =
            std::format("size_{}x{}_vs_{}x{}", rt0_desc.Width, rt0_desc.Height, internal_w, internal_h);
      }
      return {};
    }

    ID3D11Device* device = nullptr;
    ctx->GetDevice(&device);
    const bool resources_ready = device != nullptr && EnsureForwardResources(device, internal_w, internal_h);
    if (device != nullptr) device->Release();
    if (!resources_ready) return {};

    if (!blended && g_forward.draw_count < kForwardMaxDraws) {
      const falcom_world::contract::ShaderTraits vs_traits = falcom_world::contract::LookupVertexTraits(
          shader_state->stage_states[renodx::utils::shader::VERTEX_INDEX].pipeline.handle);
      if (static_cast<uint32_t>(vs_traits.srv_end) <= falcom_world::contract::kForwardEnvMaxSrvSlot) {
        WrvForwardDraw& draw = g_forward.draws[g_forward.draw_count];
        ctx->VSGetShader(&draw.vertex_shader, nullptr, nullptr);
        ctx->PSGetShader(&draw.pixel_shader, nullptr, nullptr);
        ctx->IAGetInputLayout(&draw.input_layout);
        ctx->IAGetPrimitiveTopology(&draw.topology);
        ctx->IAGetVertexBuffers(0u, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, draw.vertex_buffers.data(),
                                draw.vertex_strides.data(), draw.vertex_offsets.data());
        ctx->IAGetIndexBuffer(&draw.index_buffer, &draw.index_format, &draw.index_offset);
        ctx->RSGetState(&draw.rasterizer);
        draw.viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetViewports(&draw.viewport_count, draw.viewports.data());
        draw.scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetScissorRects(&draw.scissor_count, draw.scissors.data());
        if (g_forward.context1 == nullptr) {
          Microsoft::WRL::ComPtr<ID3D11DeviceContext1> context1;
          if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&context1)))) {
            g_forward.context1 = context1.Detach();
          }
        }
        if (g_forward.context1 != nullptr) {
          g_forward.context1->VSGetConstantBuffers1(
              0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, draw.constant_buffers[0].data(),
              draw.constant_first[0].data(), draw.constant_count[0].data());
          g_forward.context1->PSGetConstantBuffers1(
              0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT, draw.constant_buffers[1].data(),
              draw.constant_first[1].data(), draw.constant_count[1].data());
        } else {
          ctx->VSGetConstantBuffers(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT,
                                    draw.constant_buffers[0].data());
          ctx->PSGetConstantBuffers(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT,
                                    draw.constant_buffers[1].data());
        }
        ctx->VSGetShaderResources(0u, falcom_world::contract::kForwardEnvMaxSrvSlot, draw.shader_resources[0].data());
        ctx->PSGetShaderResources(0u, falcom_world::contract::kForwardEnvMaxSrvSlot, draw.shader_resources[1].data());
        ctx->VSGetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, draw.samplers[0].data());
        ctx->PSGetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, draw.samplers[1].data());
        if constexpr (std::is_same_v<Arguments, renodx::utils::command_action::DrawIndexedArguments>) {
          draw.indexed = true;
          draw.count = context.arguments.index_count;
          draw.first = context.arguments.first_index;
          draw.vertex_offset = static_cast<uint32_t>(context.arguments.vertex_offset);
          draw.instance_count = context.arguments.instance_count;
          draw.first_instance = context.arguments.first_instance;
        } else {
          draw.count = context.arguments.vertex_count;
          draw.first = context.arguments.first_vertex;
          draw.instance_count = context.arguments.instance_count;
          draw.first_instance = context.arguments.first_instance;
        }
        D3D11_RENDER_TARGET_VIEW_DESC rtv0_desc = {};
        rtvs[0]->GetDesc(&rtv0_desc);
        draw.color_format = rtv0_desc.Format;
        draw.color_width = rt0_desc.Width;
        draw.color_height = rt0_desc.Height;
        draw.rtv0 = rtvs[0].Detach();
        draw.dsv = depth.Detach();
        ++g_forward.draw_count;
      }
    }

    WrvForwardTarget& target = blended ? g_forward.lod_transparent : g_forward.lod_opaque;
    uint64_t& cleared_frame =
        blended ? g_forward.lod_transparent_clear_frame : g_forward.lod_opaque_clear_frame;
    if (target.uav == nullptr) return {};
    if (cleared_frame != frame) {
      const UINT zeros[4] = {};
      ctx->ClearUnorderedAccessViewUint(target.uav, zeros);
      cleared_frame = frame;
    }
    ID3D11UnorderedAccessView* const uav = target.uav;
    ctx->OMSetRenderTargetsAndUnorderedAccessViews(
        D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr, falcom_world::contract::kForwardEnvLodSlot, 1u,
        &uav, nullptr);
    g_forward.reason = "ok";
    if (blended) {
      ++g_forward.glass_exports;
    } else {
      ++g_forward.opaque_exports;
    }
    return {.post_callback = [](renodx::utils::command_action::CommandContext<Arguments>& post_context, const void*) {
      auto* const post_ctx = reinterpret_cast<ID3D11DeviceContext*>(
          static_cast<uintptr_t>(post_context.cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
      if (post_ctx == nullptr) return;
      ID3D11UnorderedAccessView* const none = nullptr;
      post_ctx->OMSetRenderTargetsAndUnorderedAccessViews(
          D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr,
          falcom_world::contract::kForwardEnvLodSlot, 1u, &none, nullptr);
    }};
  }

  renodx::utils::command_action::CallbackResult<renodx::utils::command_action::CommandContext<renodx::utils::command_action::DrawArguments>>
  operator()(renodx::utils::command_action::CommandContext<renodx::utils::command_action::DrawArguments>& context) const {
    return Record(context);
  }

  renodx::utils::command_action::CallbackResult<renodx::utils::command_action::CommandContext<renodx::utils::command_action::DrawIndexedArguments>>
  operator()(renodx::utils::command_action::CommandContext<renodx::utils::command_action::DrawIndexedArguments>& context) const {
    return Record(context);
  }
};

}  // namespace falcom_wrv
