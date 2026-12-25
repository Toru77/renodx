#pragma once

// WRV M4.1: pure-D3D11 forward t17 reflection export targets, u7 export binding and opaque draw-state capture.

#include <Windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <include/reshade.hpp>
#include <embed/shaders.h>

#include "../../../../utils/command_action.hpp"
#include "../../../../utils/path.hpp"
#include "../../../../utils/shader.hpp"
#include "../../world/contract/shader_contract.hpp"
#include "../../world/contract/shader_registry.hpp"
#include "../../world/pt/pt_state.hpp"
#include "./wrv_report.hpp"
#include "./wrv_types.hpp"

namespace falcom_wrv {

inline constexpr uint32_t kForwardMaxDraws = 128u;
inline constexpr uint32_t kForwardMaxGlassDraws = 64u;
// M4.2d: Falcom's dynamic bone/instance ring buffers are append-only per frame and multi-MB; copying them per draw is not
// needed for replay correctness and dominated frame time.
inline constexpr UINT kForwardMaxDynamicSrvCopyBytes = 65536u;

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
  bool premul_alpha = false;
};

struct WrvForwardCopies {
  std::array<std::array<ID3D11Buffer*, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT>, 2> constants = {};
  std::array<std::array<ID3D11Buffer*, falcom_world::contract::kForwardEnvMaxSrvSlot>, 2> resources = {};
  std::array<std::array<ID3D11ShaderResourceView*, falcom_world::contract::kForwardEnvMaxSrvSlot>, 2>
      resource_views = {};
  std::array<std::array<D3D11_SHADER_RESOURCE_VIEW_DESC, falcom_world::contract::kForwardEnvMaxSrvSlot>, 2>
      resource_view_descs = {};
  std::array<ID3D11Buffer*, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> vertices = {};
  ID3D11Buffer* indices = nullptr;
};

struct WrvForwardReplayTarget {
  ID3D11Texture2D* texture = nullptr;
  ID3D11RenderTargetView* rtv = nullptr;
  ID3D11ShaderResourceView* srv = nullptr;
};

struct WrvForwardState {
  std::shared_mutex discard_mutex;
  std::unordered_set<uint64_t> mid_frame_discarded;
  WrvForwardTarget lod_transparent = {};
  WrvForwardTarget lod_opaque = {};
  WrvForwardTarget frr_glass = {};
  WrvForwardTarget frr_char = {};
  WrvForwardTarget frr_scratch = {};
  WrvForwardTarget frr_depth_scratch = {};
  WrvForwardTarget frr_glass_history = {};
  WrvForwardTarget frr_char_history = {};
  WrvForwardTarget frr_glass_depth_history = {};
  WrvForwardTarget frr_char_depth_history = {};
  std::array<WrvForwardReplayTarget, 2> replay_targets = {};
  std::array<WrvForwardCopies, kForwardMaxDraws> copies = {};
  std::array<WrvForwardCopies, kForwardMaxGlassDraws> glass_copies = {};
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint64_t bytes = 0u;
  uint64_t stats_frame = std::numeric_limits<uint64_t>::max();
  uint32_t glass_exports = 0u;
  uint32_t opaque_exports = 0u;
  uint32_t glass_traced = 0u;
  uint32_t char_replayed = 0u;
  bool rtv0_matches_lighting_t0 = false;
  uint32_t dyn_vox_draws = 0u;
  uint32_t tier2_albedo_hits = 0u;
  std::string reason = "none";
  std::string glass_reason = "none";
  uint64_t lod_transparent_clear_frame = std::numeric_limits<uint64_t>::max();
  uint64_t lod_opaque_clear_frame = std::numeric_limits<uint64_t>::max();
  uint64_t frr_glass_frame = std::numeric_limits<uint64_t>::max();
  uint64_t replay_frame = std::numeric_limits<uint64_t>::max();
  uint64_t glass_replay_frame = std::numeric_limits<uint64_t>::max();
  uint64_t glass_history_frame = std::numeric_limits<uint64_t>::max();
  uint64_t char_history_frame = std::numeric_limits<uint64_t>::max();
  std::array<WrvForwardDraw, kForwardMaxDraws> draws = {};
  uint32_t draw_count = 0u;
  std::array<WrvForwardDraw, kForwardMaxGlassDraws> glass_draws = {};
  uint32_t glass_draw_count = 0u;
  ID3D11Resource* glass_rtv0_resource = nullptr;
  ID3D11DeviceContext1* context1 = nullptr;
  ID3DDeviceContextState* context_state = nullptr;
  ID3D11DepthStencilState* equal_depth = nullptr;
  ID3D11DepthStencilState* glass_depth_ge = nullptr;
  ID3D11DepthStencilState* glass_depth_le = nullptr;
  ID3D11BlendState* opaque_blend = nullptr;
  ID3D11BlendState* glass_alpha_blend = nullptr;
  ID3D11BlendState* glass_premul_blend = nullptr;
  ID3D11BlendState* add_blend = nullptr;
  ID3D11RasterizerState* fullscreen_raster = nullptr;
  ID3D11VertexShader* delta_vs = nullptr;
  ID3D11PixelShader* delta_ps = nullptr;
  const char* glass_flush_source = "none";
  uint32_t glass_flush_ps = 0u;
  float glass_diag_r0_luma = -1.f;
  float glass_diag_r1_luma = -1.f;
  float glass_diag_frr_luma = -1.f;
  float glass_diag_delta_max = -1.f;
  ID3D11Texture2D* diag_staging = nullptr;
};

inline WrvForwardState g_forward;
inline std::atomic<uint32_t> g_forward_dump_count{0u};
inline std::atomic<uint64_t> g_forward_dump_tick{0u};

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

inline void ReleaseForwardReplayTarget(WrvForwardReplayTarget* target) {
  if (target == nullptr) return;
  ReleaseForwardRef(&target->rtv);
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

inline void ClearForwardGlassDraws() {
  for (uint32_t index = 0u; index < g_forward.glass_draw_count; ++index) {
    ReleaseForwardDraw(&g_forward.glass_draws[index]);
  }
  g_forward.glass_draw_count = 0u;
  g_forward.glass_rtv0_resource = nullptr;
}

inline void ReleaseForwardResources() {
  for (auto& draw : g_forward.draws) ReleaseForwardDraw(&draw);
  for (auto& draw : g_forward.glass_draws) ReleaseForwardDraw(&draw);
  g_forward.draw_count = 0u;
  g_forward.glass_draw_count = 0u;
  g_forward.glass_rtv0_resource = nullptr;
  const auto release_copies = [](auto& copies_list) {
    for (auto& copies : copies_list) {
      for (auto& stage : copies.constants) {
        for (auto*& buffer : stage) ReleaseForwardRef(&buffer);
      }
      for (auto& stage : copies.resource_views) {
        for (auto*& view : stage) ReleaseForwardRef(&view);
      }
      for (auto& stage : copies.resources) {
        for (auto*& buffer : stage) ReleaseForwardRef(&buffer);
      }
      for (auto*& buffer : copies.vertices) ReleaseForwardRef(&buffer);
      ReleaseForwardRef(&copies.indices);
    }
  };
  release_copies(g_forward.copies);
  release_copies(g_forward.glass_copies);
  ReleaseForwardTarget(&g_forward.lod_transparent);
  ReleaseForwardTarget(&g_forward.lod_opaque);
  ReleaseForwardTarget(&g_forward.frr_glass);
  ReleaseForwardTarget(&g_forward.frr_char);
  ReleaseForwardTarget(&g_forward.frr_scratch);
  ReleaseForwardTarget(&g_forward.frr_depth_scratch);
  ReleaseForwardTarget(&g_forward.frr_glass_history);
  ReleaseForwardTarget(&g_forward.frr_char_history);
  ReleaseForwardTarget(&g_forward.frr_glass_depth_history);
  ReleaseForwardTarget(&g_forward.frr_char_depth_history);
  for (auto& target : g_forward.replay_targets) ReleaseForwardReplayTarget(&target);
  ReleaseForwardRef(&g_forward.context1);
  ReleaseForwardRef(&g_forward.context_state);
  ReleaseForwardRef(&g_forward.equal_depth);
  ReleaseForwardRef(&g_forward.glass_depth_ge);
  ReleaseForwardRef(&g_forward.glass_depth_le);
  ReleaseForwardRef(&g_forward.opaque_blend);
  ReleaseForwardRef(&g_forward.glass_alpha_blend);
  ReleaseForwardRef(&g_forward.glass_premul_blend);
  ReleaseForwardRef(&g_forward.add_blend);
  ReleaseForwardRef(&g_forward.fullscreen_raster);
  ReleaseForwardRef(&g_forward.delta_vs);
  ReleaseForwardRef(&g_forward.delta_ps);
  ReleaseForwardRef(&g_forward.diag_staging);
  g_forward.width = 0u;
  g_forward.height = 0u;
  g_forward.bytes = 0u;
  g_forward.stats_frame = std::numeric_limits<uint64_t>::max();
  g_forward.glass_exports = 0u;
  g_forward.opaque_exports = 0u;
  g_forward.glass_traced = 0u;
  g_forward.char_replayed = 0u;
  g_forward.rtv0_matches_lighting_t0 = false;
  g_forward.dyn_vox_draws = 0u;
  g_forward.tier2_albedo_hits = 0u;
  g_forward.glass_flush_source = "none";
  g_forward.glass_flush_ps = 0u;
  g_forward.glass_diag_r0_luma = -1.f;
  g_forward.glass_diag_r1_luma = -1.f;
  g_forward.glass_diag_frr_luma = -1.f;
  g_forward.glass_diag_delta_max = -1.f;
  g_forward.lod_transparent_clear_frame = std::numeric_limits<uint64_t>::max();
  g_forward.lod_opaque_clear_frame = std::numeric_limits<uint64_t>::max();
  g_forward.frr_glass_frame = std::numeric_limits<uint64_t>::max();
  g_forward.replay_frame = std::numeric_limits<uint64_t>::max();
  g_forward.glass_replay_frame = std::numeric_limits<uint64_t>::max();
  g_forward.glass_history_frame = std::numeric_limits<uint64_t>::max();
  g_forward.char_history_frame = std::numeric_limits<uint64_t>::max();
  g_forward.reason = "none";
  g_forward.glass_reason = "none";
  {
    const std::unique_lock lock(g_forward.discard_mutex);
    g_forward.mid_frame_discarded.clear();
  }
}

inline bool IsMidFrameDiscarded(uint64_t handle) {
  const std::shared_lock lock(g_forward.discard_mutex);
  return g_forward.mid_frame_discarded.find(handle) != g_forward.mid_frame_discarded.end();
}

// M4.2f: a dynamic buffer mapped with WRITE_DISCARD after forward draw capture has started is a per-draw ring buffer
// (for example Sora 1st's bone/instance buffers); the replay must snapshot it per draw or every draw reads the last
// character's transforms.
inline void OnForwardMapBufferRegion(reshade::api::device*, reshade::api::resource resource, uint64_t, uint64_t,
                                     reshade::api::map_access access, void**) {
  if (access != reshade::api::map_access::write_discard || g_refl_forward < 0.5f || resource.handle == 0u) return;
  if (g_forward.draw_count == 0u && g_forward.glass_draw_count == 0u) return;
  const std::unique_lock lock(g_forward.discard_mutex);
  g_forward.mid_frame_discarded.insert(resource.handle);
}

// M4.2h: drop destroyed buffer handles so a recycled address never reads as mid-frame discarded.
inline void OnForwardDestroyResource(reshade::api::device*, reshade::api::resource resource) {
  if (resource.handle == 0u) return;
  const std::unique_lock lock(g_forward.discard_mutex);
  g_forward.mid_frame_discarded.erase(resource.handle);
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
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &g_forward.frr_char)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &g_forward.frr_scratch)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R32_FLOAT, &g_forward.frr_depth_scratch)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &g_forward.frr_glass_history)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, &g_forward.frr_char_history)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R32_FLOAT, &g_forward.frr_glass_depth_history)
      || !CreateForwardTarget(device, width, height, DXGI_FORMAT_R32_FLOAT, &g_forward.frr_char_depth_history)) {
    ReleaseForwardResources();
    return false;
  }
  g_forward.width = width;
  g_forward.height = height;
  g_forward.bytes = static_cast<uint64_t>(width) * height * (4u + 4u + 8u + 8u + 8u + 4u + 8u + 8u + 4u + 4u);
  return true;
}

inline bool EnsureForwardReplayState(ID3D11Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format) {
  if (device == nullptr || width == 0u || height == 0u || format == DXGI_FORMAT_UNKNOWN) return false;
  if (g_forward.equal_depth == nullptr) {
    const D3D11_DEPTH_STENCIL_DESC desc = {
        .DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO, .DepthFunc = D3D11_COMPARISON_EQUAL,
        .StencilEnable = FALSE};
    if (FAILED(device->CreateDepthStencilState(&desc, &g_forward.equal_depth))) return false;
  }
  if (g_forward.glass_depth_ge == nullptr) {
    const D3D11_DEPTH_STENCIL_DESC desc = {
        .DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO,
        .DepthFunc = D3D11_COMPARISON_GREATER_EQUAL, .StencilEnable = FALSE};
    if (FAILED(device->CreateDepthStencilState(&desc, &g_forward.glass_depth_ge))) return false;
  }
  if (g_forward.glass_depth_le == nullptr) {
    const D3D11_DEPTH_STENCIL_DESC desc = {
        .DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO,
        .DepthFunc = D3D11_COMPARISON_LESS_EQUAL, .StencilEnable = FALSE};
    if (FAILED(device->CreateDepthStencilState(&desc, &g_forward.glass_depth_le))) return false;
  }
  if (g_forward.opaque_blend == nullptr) {
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0] = {
        .BlendEnable = FALSE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ZERO,
        .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_ZERO,
        .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
    if (FAILED(device->CreateBlendState(&desc, &g_forward.opaque_blend))) return false;
  }
  if (g_forward.glass_alpha_blend == nullptr) {
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0] = {
        .BlendEnable = TRUE, .SrcBlend = D3D11_BLEND_SRC_ALPHA, .DestBlend = D3D11_BLEND_INV_SRC_ALPHA,
        .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
        .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
    if (FAILED(device->CreateBlendState(&desc, &g_forward.glass_alpha_blend))) return false;
  }
  if (g_forward.glass_premul_blend == nullptr) {
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0] = {
        .BlendEnable = TRUE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_INV_SRC_ALPHA,
        .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
        .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
    if (FAILED(device->CreateBlendState(&desc, &g_forward.glass_premul_blend))) return false;
  }
  if (g_forward.add_blend == nullptr) {
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0] = {
        .BlendEnable = TRUE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ONE,
        .BlendOp = D3D11_BLEND_OP_ADD, .SrcBlendAlpha = D3D11_BLEND_ZERO, .DestBlendAlpha = D3D11_BLEND_ONE,
        .BlendOpAlpha = D3D11_BLEND_OP_ADD,
        .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN
                                 | D3D11_COLOR_WRITE_ENABLE_BLUE};
    if (FAILED(device->CreateBlendState(&desc, &g_forward.add_blend))) return false;
  }
  if (g_forward.fullscreen_raster == nullptr) {
    const D3D11_RASTERIZER_DESC desc = {
        .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE};
    if (FAILED(device->CreateRasterizerState(&desc, &g_forward.fullscreen_raster))) return false;
  }
#if defined(__world_bvh_blit_vs_EMBED_FILE) && defined(__world_forward_delta_EMBED_FILE)
  if (g_forward.delta_vs == nullptr
      && FAILED(device->CreateVertexShader(__world_bvh_blit_vs.data(), __world_bvh_blit_vs.size(), nullptr,
                                           &g_forward.delta_vs))) {
    return false;
  }
  if (g_forward.delta_ps == nullptr
      && FAILED(device->CreatePixelShader(__world_forward_delta.data(), __world_forward_delta.size(), nullptr,
                                          &g_forward.delta_ps))) {
    return false;
  }
#else
  return false;
#endif
  if (g_forward.context_state == nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Device1> device1;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device1)))) return false;
    D3D_FEATURE_LEVEL level = device->GetFeatureLevel();
    if (FAILED(device1->CreateDeviceContextState(
            ((device->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0u
                 ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED : 0u),
            &level, 1u, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr, &g_forward.context_state))) {
      return false;
    }
  }
  D3D11_TEXTURE2D_DESC existing = {};
  if (g_forward.replay_targets[0].texture != nullptr) {
    g_forward.replay_targets[0].texture->GetDesc(&existing);
  }
  if (g_forward.replay_targets[0].texture == nullptr || existing.Width != width || existing.Height != height
      || existing.Format != format) {
    if (g_forward.replay_targets[0].texture != nullptr) {
      const uint64_t old_bytes =
          static_cast<uint64_t>(existing.Width) * existing.Height * 8u * g_forward.replay_targets.size();
      g_forward.bytes = g_forward.bytes >= old_bytes ? g_forward.bytes - old_bytes : 0u;
    }
    for (auto& target : g_forward.replay_targets) ReleaseForwardReplayTarget(&target);
    const D3D11_TEXTURE2D_DESC desc = {
        .Width = width,
        .Height = height,
        .MipLevels = 1u,
        .ArraySize = 1u,
        .Format = format,
        .SampleDesc = {.Count = 1u, .Quality = 0u},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
    };
    for (auto& target : g_forward.replay_targets) {
      if (FAILED(device->CreateTexture2D(&desc, nullptr, &target.texture))
          || FAILED(device->CreateRenderTargetView(target.texture, nullptr, &target.rtv))
          || FAILED(device->CreateShaderResourceView(target.texture, nullptr, &target.srv))) {
        for (auto& failed : g_forward.replay_targets) ReleaseForwardReplayTarget(&failed);
        return false;
      }
    }
    g_forward.bytes += static_cast<uint64_t>(width) * height * 8u * g_forward.replay_targets.size();
  }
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
      ClearForwardGlassDraws();
      g_forward.glass_exports = 0u;
      g_forward.opaque_exports = 0u;
      g_forward.glass_traced = 0u;
      g_forward.char_replayed = 0u;
      g_forward.rtv0_matches_lighting_t0 = false;
      g_forward.dyn_vox_draws = 0u;
      g_forward.tier2_albedo_hits = 0u;
      g_forward.reason = "none";
      g_forward.glass_reason = "none";
      g_forward.glass_flush_source = "none";
      g_forward.glass_flush_ps = 0u;
      g_forward.stats_frame = frame;
    }
    Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
    FLOAT blend_factor[4] = {};
    UINT sample_mask = 0u;
    ctx->OMGetBlendState(blend.GetAddressOf(), blend_factor, &sample_mask);
    bool blended = false;
    bool premul_alpha = false;
    uint32_t src_blend = 0u;
    uint32_t dest_blend = 0u;
    if (blend) {
      D3D11_BLEND_DESC blend_desc = {};
      blend->GetDesc(&blend_desc);
      blended = blend_desc.RenderTarget[0].BlendEnable != FALSE;
      premul_alpha = blended && blend_desc.RenderTarget[0].SrcBlend == D3D11_BLEND_ONE;
      src_blend = static_cast<uint32_t>(blend_desc.RenderTarget[0].SrcBlend);
      dest_blend = static_cast<uint32_t>(blend_desc.RenderTarget[0].DestBlend);
      if (blended) {
        Microsoft::WRL::ComPtr<ID3D11DepthStencilState> ds_state;
        UINT stencil_ref = 0u;
        ctx->OMGetDepthStencilState(ds_state.GetAddressOf(), &stencil_ref);
        if (ds_state) {
          D3D11_DEPTH_STENCIL_DESC ds_desc = {};
          ds_state->GetDesc(&ds_desc);
          if (ds_desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ZERO
              && blend_desc.RenderTarget[1].RenderTargetWriteMask == 0u) {
            if (g_forward.glass_exports == 0u) {
              g_forward.glass_reason = "no_depth_write";
            }
            return {};
          }
        }
      }
    }
    bool patched = false;
    int32_t gbuffer_flag = -1;
    bool record_live = false;
    std::string patch_status;
    {
      auto& registry = falcom_world::contract::Registry();
      std::shared_lock lock(registry.mutex);
      const auto status = registry.forward_env_patch.find(traits.hash);
      if (status != registry.forward_env_patch.end()) {
        patched = std::string_view(status->second).starts_with("patched");
        if (!patched) patch_status = status->second;
      }
      const auto info = registry.forward_env.find(traits.hash);
      if (info != registry.forward_env.end()) gbuffer_flag = info->second.gbuffer_flag;
      const auto live = registry.forward_env_live.find(traits.hash);
      if (live == registry.forward_env_live.end()) {
        record_live = true;
      } else {
        record_live = blended ? !live->second.seen_blended : !live->second.seen_opaque;
      }
    }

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
    D3D11_TEXTURE2D_DESC rt0_desc = {};
    if (rtvs[0]) {
      Microsoft::WRL::ComPtr<ID3D11Resource> rt0_resource;
      rtvs[0]->GetResource(rt0_resource.GetAddressOf());
      Microsoft::WRL::ComPtr<ID3D11Texture2D> rt0_texture;
      if (rt0_resource) rt0_resource.As(&rt0_texture);
      if (rt0_texture) rt0_texture->GetDesc(&rt0_desc);
    }
    if (record_live) {
      auto& registry = falcom_world::contract::Registry();
      std::unique_lock lock(registry.mutex);
      auto& live = registry.forward_env_live[traits.hash];
      const bool already_seen = blended ? live.seen_blended : live.seen_opaque;
      if (!already_seen) {
        if (blended) {
          live.seen_blended = true;
        } else {
          live.seen_opaque = true;
        }
        live.src_blend = src_blend;
        live.dest_blend = dest_blend;
        live.rtv_count = target_count;
        live.rt0_w = rt0_desc.Width;
        live.rt0_h = rt0_desc.Height;
      }
    }

    if (!patched) {
      if (g_forward.glass_exports == 0u && g_forward.opaque_exports == 0u) {
        g_forward.reason = "not_patched";
      }
      if (blended && g_forward.glass_exports == 0u) {
        if (patch_status.empty()) {
          g_forward.glass_reason = "not_patched(missing)";
        } else {
          std::replace(patch_status.begin(), patch_status.end(), ' ', '_');
          g_forward.glass_reason = "not_patched(" + patch_status + ")";
        }
      }
      return {};
    }

    if (gbuffer_flag >= 0) {
      const uint32_t flag = static_cast<uint32_t>(gbuffer_flag);
      const bool accepted =
          blended ? (flag == 0u
                     || (flag & (falcom_world::contract::kForwardEnvGlassFlag
                                 | falcom_world::contract::kForwardEnvCharacterFlag)) != 0u)
                  : (flag & falcom_world::contract::kForwardEnvCharacterFlag) != 0u;
      if (!accepted) {
        if (blended && g_forward.glass_exports == 0u) {
          g_forward.glass_reason = "flag";
        }
        return {};
      }
    }
    if (!(blended ? WrvForwardGlassOn() : WrvForwardCharactersOn())) return {};

    if (target_count > falcom_world::contract::kForwardEnvLodSlot || !rtvs[0]) {
      if (g_forward.glass_exports == 0u && g_forward.opaque_exports == 0u) {
        g_forward.reason = "targets";
      }
      if (blended && g_forward.glass_exports == 0u) {
        g_forward.glass_reason = "targets";
      }
      return {};
    }
    for (const auto& uav : uavs) {
      if (uav) {
        if (g_forward.glass_exports == 0u && g_forward.opaque_exports == 0u) {
          g_forward.reason = "uav";
        }
        if (blended && g_forward.glass_exports == 0u) {
          g_forward.glass_reason = "uav";
        }
        return {};
      }
    }
    if (rt0_desc.Width != internal_w || rt0_desc.Height != internal_h) {
      if (g_forward.glass_exports == 0u && g_forward.opaque_exports == 0u) {
        g_forward.reason =
            std::format("size_{}x{}_vs_{}x{}", rt0_desc.Width, rt0_desc.Height, internal_w, internal_h);
      }
      if (blended && g_forward.glass_exports == 0u) {
        g_forward.glass_reason =
            std::format("size_{}x{}_vs_{}x{}", rt0_desc.Width, rt0_desc.Height, internal_w, internal_h);
      }
      return {};
    }
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    ctx->GetDevice(device.GetAddressOf());
    if (!device || !EnsureForwardResources(device.Get(), internal_w, internal_h)) return {};

    const uint32_t max_draws = static_cast<uint32_t>(
        std::clamp<long>(std::lround(g_refl_forward_max_draws), 8L, static_cast<long>(kForwardMaxDraws)));
    WrvForwardDraw* const list_draws = blended ? g_forward.glass_draws.data() : g_forward.draws.data();
    WrvForwardCopies* const list_copies = blended ? g_forward.glass_copies.data() : g_forward.copies.data();
    uint32_t* const list_count = blended ? &g_forward.glass_draw_count : &g_forward.draw_count;
    const uint32_t draw_cap = blended ? std::min(max_draws, kForwardMaxGlassDraws) : max_draws;
    if (!depth) {
      if (blended && g_forward.glass_exports == 0u) {
        g_forward.glass_reason = "no_depth";
      }
      return {};
    }
    if (*list_count > 0u && (rtvs[0].Get() != list_draws[0].rtv0 || depth.Get() != list_draws[0].dsv)) {
      if (blended && g_forward.glass_exports == 0u) {
        g_forward.glass_reason = "rtv_mismatch";
      }
      return {};
    }

    if (*list_count < draw_cap) {
      const falcom_world::contract::ShaderTraits vs_traits = falcom_world::contract::LookupVertexTraits(
          shader_state->stage_states[renodx::utils::shader::VERTEX_INDEX].pipeline.handle);
      if (static_cast<uint32_t>(vs_traits.srv_end) <= falcom_world::contract::kForwardEnvMaxSrvSlot) {
        WrvForwardDraw& draw = list_draws[*list_count];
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
        draw.premul_alpha = premul_alpha;
        D3D11_RENDER_TARGET_VIEW_DESC rtv0_desc = {};
        rtvs[0]->GetDesc(&rtv0_desc);
        draw.color_format = rtv0_desc.Format;
        draw.color_width = rt0_desc.Width;
        draw.color_height = rt0_desc.Height;
        draw.rtv0 = rtvs[0].Detach();
        draw.dsv = depth.Detach();
        WrvForwardCopies& copies = list_copies[*list_count];
        const auto copy_buffer = [&](ID3D11Buffer** storage, ID3D11Buffer* source, UINT bind_flags,
                                     UINT byte_offset, UINT byte_size, bool* recreated) -> bool {
          if (recreated != nullptr) *recreated = false;
          D3D11_BUFFER_DESC wanted = {};
          source->GetDesc(&wanted);
          const UINT source_bytes = wanted.ByteWidth;
          byte_offset = std::min(byte_offset, source_bytes);
          const UINT copy_bytes = (byte_size > 0u && byte_offset + byte_size <= source_bytes)
              ? byte_size
              : (source_bytes - byte_offset);
          const UINT alloc_bytes = (bind_flags & D3D11_BIND_CONSTANT_BUFFER) != 0u
              ? std::max<UINT>(16u, (copy_bytes + 15u) & ~15u)
              : copy_bytes;
          wanted.ByteWidth = alloc_bytes;
          wanted.Usage = D3D11_USAGE_DEFAULT;
          wanted.CPUAccessFlags = 0u;
          wanted.BindFlags = bind_flags;
          wanted.MiscFlags &= (D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
          D3D11_BUFFER_DESC existing = {};
          if (*storage != nullptr) (*storage)->GetDesc(&existing);
          bool did_recreate = false;
          if (*storage == nullptr || existing.ByteWidth < alloc_bytes || existing.BindFlags != wanted.BindFlags
              || existing.MiscFlags != wanted.MiscFlags || existing.StructureByteStride != wanted.StructureByteStride) {
            ReleaseForwardRef(storage);
            if (FAILED(device->CreateBuffer(&wanted, nullptr, storage))) return false;
            did_recreate = true;
            if (recreated != nullptr) *recreated = true;
          }
          if (copy_bytes == 0u) return true;
          const UINT dst_bytes = did_recreate ? alloc_bytes : existing.ByteWidth;
          if (byte_offset == 0u && copy_bytes == source_bytes && dst_bytes == source_bytes) {
            ctx->CopyResource(*storage, source);
          } else {
            const D3D11_BOX box = {byte_offset, 0u, 0u, byte_offset + copy_bytes, 1u, 1u};
            ctx->CopySubresourceRegion(*storage, 0u, 0u, 0u, 0u, source, 0u, &box);
          }
          return true;
        };
        bool snapshot_ok = true;
        for (uint32_t stage = 0u; stage < 2u && snapshot_ok; ++stage) {
          for (uint32_t slot = 0u; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
            ID3D11Buffer* const source = draw.constant_buffers[stage][slot];
            if (source == nullptr) continue;
            D3D11_BUFFER_DESC source_desc = {};
            source->GetDesc(&source_desc);
            if (source_desc.Usage != D3D11_USAGE_DYNAMIC) continue;
            const UINT offset_bytes = draw.constant_first[stage][slot] * 16u;
            const UINT size_bytes = draw.constant_count[stage][slot] * 16u;
            if (!copy_buffer(&copies.constants[stage][slot], source, D3D11_BIND_CONSTANT_BUFFER, offset_bytes,
                             size_bytes, nullptr)) {
              snapshot_ok = false;
              break;
            }
            if (offset_bytes > 0u || size_bytes > 0u) {
              draw.constant_first[stage][slot] = 0u;
              draw.constant_count[stage][slot] = 0u;
            }
            source->Release();
            copies.constants[stage][slot]->AddRef();
            draw.constant_buffers[stage][slot] = copies.constants[stage][slot];
          }
        }
        if (snapshot_ok) {
          for (uint32_t slot = 0u; slot < D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT; ++slot) {
            ID3D11Buffer* const source = draw.vertex_buffers[slot];
            if (source == nullptr) continue;
            D3D11_BUFFER_DESC source_desc = {};
            source->GetDesc(&source_desc);
            if (source_desc.Usage != D3D11_USAGE_DYNAMIC) continue;
            const bool discarded_mid_frame = IsMidFrameDiscarded(reinterpret_cast<uint64_t>(source));
            if (!discarded_mid_frame && source_desc.ByteWidth > kForwardMaxDynamicSrvCopyBytes) continue;
            if (!copy_buffer(&copies.vertices[slot], source, D3D11_BIND_VERTEX_BUFFER, 0u, 0u, nullptr)) {
              snapshot_ok = false;
              break;
            }
            source->Release();
            copies.vertices[slot]->AddRef();
            draw.vertex_buffers[slot] = copies.vertices[slot];
          }
        }
        if (snapshot_ok && draw.index_buffer != nullptr) {
          D3D11_BUFFER_DESC source_desc = {};
          draw.index_buffer->GetDesc(&source_desc);
          if (source_desc.Usage == D3D11_USAGE_DYNAMIC) {
            const bool discarded_mid_frame = IsMidFrameDiscarded(reinterpret_cast<uint64_t>(draw.index_buffer));
            if (discarded_mid_frame || source_desc.ByteWidth <= kForwardMaxDynamicSrvCopyBytes) {
              if (!copy_buffer(&copies.indices, draw.index_buffer, D3D11_BIND_INDEX_BUFFER, 0u, 0u, nullptr)) {
                snapshot_ok = false;
              } else {
                draw.index_buffer->Release();
                copies.indices->AddRef();
                draw.index_buffer = copies.indices;
              }
            }
          }
        }
        if (snapshot_ok) {
          for (uint32_t stage = 0u; stage < 2u && snapshot_ok; ++stage) {
            for (uint32_t slot = 0u; slot < falcom_world::contract::kForwardEnvMaxSrvSlot; ++slot) {
              ID3D11ShaderResourceView* const view = draw.shader_resources[stage][slot];
              if (view == nullptr) continue;
              D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
              view->GetDesc(&view_desc);
              if (view_desc.ViewDimension != D3D11_SRV_DIMENSION_BUFFER
                  && view_desc.ViewDimension != D3D11_SRV_DIMENSION_BUFFEREX) {
                continue;
              }
              Microsoft::WRL::ComPtr<ID3D11Resource> resource;
              view->GetResource(resource.GetAddressOf());
              Microsoft::WRL::ComPtr<ID3D11Buffer> buffer;
              if (resource) resource.As(&buffer);
              D3D11_BUFFER_DESC buffer_desc = {};
              if (buffer) buffer->GetDesc(&buffer_desc);
              if (!buffer || buffer_desc.Usage != D3D11_USAGE_DYNAMIC) continue;
              UINT byte_offset = 0u;
              UINT byte_size = 0u;
              D3D11_SHADER_RESOURCE_VIEW_DESC copied_view_desc = view_desc;
              if (buffer_desc.StructureByteStride > 0u && view_desc.ViewDimension == D3D11_SRV_DIMENSION_BUFFER) {
                const UINT stride = buffer_desc.StructureByteStride;
                byte_offset = view_desc.Buffer.FirstElement * stride;
                byte_size = view_desc.Buffer.NumElements * stride;
                copied_view_desc.Buffer.FirstElement = 0u;
              }
              const bool discarded_mid_frame = IsMidFrameDiscarded(reinterpret_cast<uint64_t>(buffer.Get()));
              if (!discarded_mid_frame
                  && (buffer_desc.ByteWidth > kForwardMaxDynamicSrvCopyBytes
                      || byte_size > kForwardMaxDynamicSrvCopyBytes)) {
                continue;
              }
              bool buffer_recreated = false;
              if (!copy_buffer(&copies.resources[stage][slot], buffer.Get(), D3D11_BIND_SHADER_RESOURCE,
                               byte_offset, byte_size, &buffer_recreated)) {
                snapshot_ok = false;
                break;
              }
              ID3D11ShaderResourceView* cached_view = copies.resource_views[stage][slot];
              const bool recreate_view = buffer_recreated || cached_view == nullptr
                  || std::memcmp(&copies.resource_view_descs[stage][slot], &copied_view_desc,
                                 sizeof(copied_view_desc)) != 0;
              if (recreate_view) {
                ReleaseForwardRef(&copies.resource_views[stage][slot]);
                Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> copied_view;
                if (FAILED(device->CreateShaderResourceView(copies.resources[stage][slot], &copied_view_desc,
                                                            copied_view.GetAddressOf()))) {
                  snapshot_ok = false;
                  break;
                }
                copies.resource_views[stage][slot] = copied_view.Detach();
                copies.resource_view_descs[stage][slot] = copied_view_desc;
                cached_view = copies.resource_views[stage][slot];
              }
              cached_view->AddRef();
              view->Release();
              draw.shader_resources[stage][slot] = cached_view;
            }
          }
        }
        if (snapshot_ok) {
          if (blended && *list_count == 0u && draw.rtv0 != nullptr) {
            ID3D11Resource* res = nullptr;
            draw.rtv0->GetResource(&res);
            g_forward.glass_rtv0_resource = res;
            if (res != nullptr) res->Release();
          }
          ++(*list_count);
          if (blended) {
            ++g_forward.glass_exports;
            g_forward.glass_reason = "ok";
          } else {
            ++g_forward.opaque_exports;
          }
          g_forward.reason = "ok";
        } else {
          ReleaseForwardDraw(&draw);
        }
      } else if (blended && g_forward.glass_exports == 0u) {
        g_forward.glass_reason = "vs_srv_slot";
      }
    }
    return {};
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

// M4.2c: shared per-draw state binding for both forward replay passes. Pass 0 (export_uav != nullptr) binds one scratch
// RTV and the u7 export while t49/t50 stay unbound (the cube); the resolve pass replays with t49/t50 set to the traced
// reflection and export.
inline void ReplayForwardDraws(ID3D11DeviceContext* ctx, WrvForwardDraw* draws, uint32_t draw_count,
                               ID3D11RenderTargetView* target_rtv, ID3D11UnorderedAccessView* export_uav,
                               ID3D11DepthStencilState* depth_state, bool is_glass,
                               ID3D11ShaderResourceView* frr_srv, ID3D11ShaderResourceView* lod_srv) {
  ID3D11RenderTargetView* const target = target_rtv;
  ID3D11ShaderResourceView* const frr_views[2] = {frr_srv, lod_srv};
  for (uint32_t i = 0u; i < draw_count; ++i) {
    WrvForwardDraw& draw = draws[i];
    if (export_uav != nullptr) {
      ID3D11UnorderedAccessView* const uav = export_uav;
      ctx->OMSetRenderTargetsAndUnorderedAccessViews(1u, &target, draw.dsv,
                                                     falcom_world::contract::kForwardEnvLodSlot, 1u, &uav, nullptr);
    } else {
      ctx->OMSetRenderTargets(1u, &target, draw.dsv);
    }
    ID3D11BlendState* const blend_state = is_glass
        ? (draw.premul_alpha ? g_forward.glass_premul_blend : g_forward.glass_alpha_blend)
        : g_forward.opaque_blend;
    ctx->OMSetDepthStencilState(depth_state, 0u);
    ctx->OMSetBlendState(blend_state, nullptr, 0xFFFFFFFFu);
    ctx->IASetInputLayout(draw.input_layout);
    ctx->IASetPrimitiveTopology(draw.topology);
    ctx->IASetVertexBuffers(0u, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, draw.vertex_buffers.data(),
                            draw.vertex_strides.data(), draw.vertex_offsets.data());
    ctx->IASetIndexBuffer(draw.index_buffer, draw.index_format, draw.index_offset);
    ctx->VSSetShader(draw.vertex_shader, nullptr, 0u);
    ctx->PSSetShader(draw.pixel_shader, nullptr, 0u);
    ctx->RSSetState(draw.rasterizer);
    ctx->RSSetViewports(draw.viewport_count, draw.viewports.data());
    ctx->RSSetScissorRects(draw.scissor_count, draw.scissors.data());
    for (uint32_t stage = 0u; stage < 2u; ++stage) {
      for (uint32_t slot = 0u; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
        ID3D11Buffer* const buffer = draw.constant_buffers[stage][slot];
        UINT first = draw.constant_first[stage][slot];
        UINT constant_count = draw.constant_count[stage][slot];
        if (stage == 0u) {
          if (first == 0u) {
            ctx->VSSetConstantBuffers(slot, 1u, &buffer);
          } else {
            g_forward.context1->VSSetConstantBuffers1(slot, 1u, &buffer, &first, &constant_count);
          }
        } else {
          if (first == 0u) {
            ctx->PSSetConstantBuffers(slot, 1u, &buffer);
          } else {
            g_forward.context1->PSSetConstantBuffers1(slot, 1u, &buffer, &first, &constant_count);
          }
        }
      }
    }
    ctx->VSSetShaderResources(0u, falcom_world::contract::kForwardEnvMaxSrvSlot, draw.shader_resources[0].data());
    ctx->PSSetShaderResources(0u, falcom_world::contract::kForwardEnvMaxSrvSlot, draw.shader_resources[1].data());
    ctx->VSSetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, draw.samplers[0].data());
    ctx->PSSetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, draw.samplers[1].data());
    ctx->PSSetShaderResources(falcom_world::contract::kForwardEnvFrrSlot, 2u, frr_views);
    if (draw.indexed) {
      ctx->DrawIndexedInstanced(draw.count, draw.instance_count, draw.first, static_cast<INT>(draw.vertex_offset),
                                draw.first_instance);
    } else {
      ctx->DrawInstanced(draw.count, draw.instance_count, draw.first, draw.first_instance);
    }
  }
}

// M4.2c Pass 0: replays this frame's captured list in the private context state, writes the opaque/glass export to u7 and
// the cube colour to replay_targets[0]. Returns false before touching state if the replay objects are not ready.
inline bool RunForwardReplayExportPass(ID3D11DeviceContext* ctx, bool is_glass, bool depth_inverted) {
  using Microsoft::WRL::ComPtr;
  if (ctx == nullptr) return false;
  WrvForwardDraw* const draws = is_glass ? g_forward.glass_draws.data() : g_forward.draws.data();
  const uint32_t count = is_glass ? g_forward.glass_draw_count : g_forward.draw_count;
  WrvForwardTarget* const lod_target = is_glass ? &g_forward.lod_transparent : &g_forward.lod_opaque;
  if (count == 0u || draws[0].rtv0 == nullptr || lod_target->uav == nullptr) return false;
  ID3D11Device* device = nullptr;
  ctx->GetDevice(&device);
  const bool ready = device != nullptr
      && EnsureForwardReplayState(device, draws[0].color_width, draws[0].color_height, draws[0].color_format);
  if (device != nullptr) device->Release();
  if (!ready || g_forward.context1 == nullptr || g_forward.context_state == nullptr) return false;

  ComPtr<ID3DDeviceContextState> previous;
  g_forward.context1->SwapDeviceContextState(g_forward.context_state, previous.GetAddressOf());
  const UINT uav_zeros[4] = {};
  ctx->ClearUnorderedAccessViewUint(lod_target->uav, uav_zeros);
  const FLOAT target_zeros[4] = {};
  ctx->ClearRenderTargetView(g_forward.replay_targets[0].rtv, target_zeros);
  ID3D11DepthStencilState* const depth_state =
      is_glass ? (depth_inverted ? g_forward.glass_depth_ge : g_forward.glass_depth_le) : g_forward.equal_depth;
  ReplayForwardDraws(ctx, draws, count, g_forward.replay_targets[0].rtv, lod_target->uav, depth_state, is_glass,
                     nullptr, nullptr);
  ctx->ClearState();
  g_forward.context1->SwapDeviceContextState(previous.Get(), nullptr);
  return true;
}

// M4.2c Pass 1 + delta resolve: replays the same list with t49/t50 bound, then adds (FRR - cube) into list[0].rtv0 where
// FRR is valid. Releases that list's captures and marks its replay frame.
inline void RunForwardReplayResolvePass(ID3D11DeviceContext* ctx, bool is_glass, bool depth_inverted) {
  using Microsoft::WRL::ComPtr;
  if (ctx == nullptr) return;
  WrvForwardDraw* const draws = is_glass ? g_forward.glass_draws.data() : g_forward.draws.data();
  const uint32_t count = is_glass ? g_forward.glass_draw_count : g_forward.draw_count;
  WrvForwardTarget* const lod_target = is_glass ? &g_forward.lod_transparent : &g_forward.lod_opaque;
  WrvForwardTarget* const frr_target = is_glass ? &g_forward.frr_glass : &g_forward.frr_char;
  if (count == 0u || draws[0].rtv0 == nullptr || frr_target->srv == nullptr || lod_target->srv == nullptr
      || g_forward.replay_targets[0].srv == nullptr || g_forward.replay_targets[1].rtv == nullptr
      || g_forward.context1 == nullptr || g_forward.context_state == nullptr) {
    return;
  }
  const uint64_t frame = internal::g_render.frame;
  ComPtr<ID3DDeviceContextState> previous;
  g_forward.context1->SwapDeviceContextState(g_forward.context_state, previous.GetAddressOf());
  const FLOAT zeros[4] = {};
  ctx->ClearRenderTargetView(g_forward.replay_targets[1].rtv, zeros);
  ID3D11DepthStencilState* const depth_state =
      is_glass ? (depth_inverted ? g_forward.glass_depth_ge : g_forward.glass_depth_le) : g_forward.equal_depth;
  ReplayForwardDraws(ctx, draws, count, g_forward.replay_targets[1].rtv, nullptr, depth_state, is_glass,
                     frr_target->srv, lod_target->srv);

  ID3D11RenderTargetView* const color_target = draws[0].rtv0;
  ctx->OMSetRenderTargets(1u, &color_target, nullptr);
  ctx->OMSetBlendState(g_forward.add_blend, nullptr, 0xFFFFFFFFu);
  ctx->OMSetDepthStencilState(nullptr, 0u);
  ctx->RSSetState(g_forward.fullscreen_raster);
  const D3D11_VIEWPORT viewport = {0.f, 0.f, static_cast<float>(draws[0].color_width),
                                   static_cast<float>(draws[0].color_height), 0.f, 1.f};
  ctx->RSSetViewports(1u, &viewport);
  ctx->IASetInputLayout(nullptr);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  ctx->VSSetShader(g_forward.delta_vs, nullptr, 0u);
  ctx->PSSetShader(g_forward.delta_ps, nullptr, 0u);
  ID3D11ShaderResourceView* const delta_views[3] = {g_forward.replay_targets[0].srv,
                                                     g_forward.replay_targets[1].srv, frr_target->srv};
  ctx->PSSetShaderResources(0u, 3u, delta_views);
  ctx->Draw(3u, 0u);

  if (is_glass && (frame % 30u == 0u) && g_forward.replay_targets[0].texture != nullptr
      && g_forward.replay_targets[1].texture != nullptr && frr_target->texture != nullptr) {
    if (g_forward.diag_staging == nullptr) {
      ComPtr<ID3D11Device> device;
      ctx->GetDevice(device.GetAddressOf());
      if (device) {
        const D3D11_TEXTURE2D_DESC staging_desc = {
            .Width = 16u,
            .Height = 16u,
            .MipLevels = 1u,
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .SampleDesc = {.Count = 1u, .Quality = 0u},
            .Usage = D3D11_USAGE_STAGING,
            .BindFlags = 0u,
            .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
            .MiscFlags = 0u,
        };
        device->CreateTexture2D(&staging_desc, nullptr, &g_forward.diag_staging);
      }
    }
    if (g_forward.diag_staging != nullptr) {
      const auto half_to_float = [](uint16_t bits) -> float {
        const uint32_t sign = (static_cast<uint32_t>(bits) & 0x8000u) << 16u;
        const uint32_t exp = (static_cast<uint32_t>(bits) >> 10u) & 0x1Fu;
        const uint32_t mant = static_cast<uint32_t>(bits) & 0x03FFu;
        uint32_t out_bits = 0u;
        if (exp == 0u) {
          if (mant == 0u) {
            out_bits = sign;
          } else {
            uint32_t e = 127u - 14u;
            uint32_t m = mant;
            while ((m & 0x0400u) == 0u) {
              m <<= 1u;
              --e;
            }
            out_bits = sign | (e << 23u) | ((m & 0x03FFu) << 13u);
          }
        } else if (exp == 31u) {
          out_bits = sign | 0x7F800000u | (mant << 13u);
        } else {
          out_bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
        }
        float value = 0.f;
        std::memcpy(&value, &out_bits, sizeof(value));
        return value;
      };
      const auto sample_box = [&](ID3D11Texture2D* tex, std::array<float, 16u * 16u * 3u>* out_rgb,
                                  float* out_luma) -> bool {
        D3D11_TEXTURE2D_DESC desc = {};
        tex->GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT || desc.Width < 16u || desc.Height < 16u) return false;
        const UINT max_x = desc.Width - 16u;
        const UINT max_y = desc.Height - 16u;
        const UINT box_x = std::min(desc.Width > 16u ? (desc.Width / 2u - 8u) : 0u, max_x);
        const UINT box_y = std::min(desc.Height > 16u ? ((desc.Height * 3u) / 4u - 8u) : 0u, max_y);
        const D3D11_BOX box = {box_x, box_y, 0u, box_x + 16u, box_y + 16u, 1u};
        ctx->CopySubresourceRegion(g_forward.diag_staging, 0u, 0u, 0u, 0u, tex, 0u, &box);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(ctx->Map(g_forward.diag_staging, 0u, D3D11_MAP_READ, 0u, &mapped))) return false;
        const auto* base = static_cast<const uint8_t*>(mapped.pData);
        double luma_sum = 0.0;
        for (UINT y = 0u; y < 16u; ++y) {
          const auto* row = reinterpret_cast<const uint16_t*>(base + static_cast<size_t>(y) * mapped.RowPitch);
          for (UINT x = 0u; x < 16u; ++x) {
            const float r = half_to_float(row[x * 4u + 0u]);
            const float g = half_to_float(row[x * 4u + 1u]);
            const float b = half_to_float(row[x * 4u + 2u]);
            const size_t idx = (static_cast<size_t>(y) * 16u + x) * 3u;
            (*out_rgb)[idx + 0u] = r;
            (*out_rgb)[idx + 1u] = g;
            (*out_rgb)[idx + 2u] = b;
            luma_sum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
          }
        }
        ctx->Unmap(g_forward.diag_staging, 0u);
        *out_luma = static_cast<float>(luma_sum / 256.0);
        return true;
      };
      std::array<float, 16u * 16u * 3u> r0_rgb = {};
      std::array<float, 16u * 16u * 3u> r1_rgb = {};
      std::array<float, 16u * 16u * 3u> frr_rgb = {};
      float r0_luma = -1.f;
      float r1_luma = -1.f;
      float frr_luma = -1.f;
      const bool ok_r0 = sample_box(g_forward.replay_targets[0].texture, &r0_rgb, &r0_luma);
      const bool ok_r1 = sample_box(g_forward.replay_targets[1].texture, &r1_rgb, &r1_luma);
      const bool ok_frr = sample_box(frr_target->texture, &frr_rgb, &frr_luma);
      g_forward.glass_diag_r0_luma = r0_luma;
      g_forward.glass_diag_r1_luma = r1_luma;
      g_forward.glass_diag_frr_luma = frr_luma;
      if (ok_r0 && ok_r1) {
        float dmax = 0.f;
        for (size_t i = 0u; i < r0_rgb.size(); ++i) {
          dmax = std::max(dmax, std::fabs(r1_rgb[i] - r0_rgb[i]));
        }
        g_forward.glass_diag_delta_max = dmax;
      } else {
        g_forward.glass_diag_delta_max = -1.f;
      }
      (void)ok_frr;
    }
  }

  ctx->ClearState();
  g_forward.context1->SwapDeviceContextState(previous.Get(), nullptr);
  if (is_glass) {
    ClearForwardGlassDraws();
    g_forward.glass_traced += count;
    g_forward.glass_replay_frame = frame;
  } else {
    ClearForwardDraws();
    g_forward.char_replayed = count;
    g_forward.replay_frame = frame;
  }
}

// M4.2f: writes every observed forward-env shader's manifest row and original/patched bytecode to
// <exe_dir>/renodx-dev/falcomengine-plus/wrv/forward_shaders so Sora 1st/Kai/Sora 2nd forward shaders can be inspected.
inline uint32_t DumpForwardShadersToDisk(const char* game) {
  const std::filesystem::path directory = renodx::utils::path::GetExecutableBasePath() / "renodx-dev"
      / "falcomengine-plus" / "wrv" / "forward_shaders";
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) return 0u;

  std::unordered_map<uint32_t, falcom_world::contract::ForwardEnvInfo> env;
  std::unordered_map<uint32_t, std::string> patch;
  std::unordered_map<uint32_t, std::vector<uint8_t>> bytecode;
  std::unordered_map<uint32_t, std::vector<uint8_t>> patched;
  std::unordered_map<uint32_t, falcom_world::contract::ForwardEnvLiveInfo> live;
  {
    auto& registry = falcom_world::contract::Registry();
    std::shared_lock lock(registry.mutex);
    env = registry.forward_env;
    patch = registry.forward_env_patch;
    bytecode = registry.forward_env_bytecode;
    patched = registry.forward_env_patched;
    live = registry.forward_env_live;
  }

  std::vector<uint32_t> hashes;
  const auto collect_hashes = [&hashes](const auto& map) {
    for (const auto& entry : map) {
      hashes.push_back(entry.first);
    }
  };
  collect_hashes(env);
  collect_hashes(patch);
  collect_hashes(bytecode);
  collect_hashes(live);
  std::sort(hashes.begin(), hashes.end());
  hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());

  std::string manifest = std::format("game={}\n", game != nullptr ? game : "unknown");
  for (const uint32_t hash : hashes) {
    const auto env_it = env.find(hash);
    const falcom_world::contract::ForwardEnvInfo info =
        env_it != env.end() ? env_it->second : falcom_world::contract::ForwardEnvInfo{};
    std::string status = "missing";
    const auto patch_it = patch.find(hash);
    if (patch_it != patch.end()) status = patch_it->second;
    const int32_t srv_max = info.srv_slots.empty() ? -1 : static_cast<int32_t>(info.srv_slots.back());
    std::string live_text = "none";
    uint32_t rtv_count = 0u;
    uint32_t rt0_w = 0u;
    uint32_t rt0_h = 0u;
    uint32_t src_blend = 0u;
    uint32_t dest_blend = 0u;
    if (const auto live_it = live.find(hash); live_it != live.end()) {
      const auto& observation = live_it->second;
      if (observation.seen_blended && observation.seen_opaque) {
        live_text = "both";
      } else if (observation.seen_blended) {
        live_text = "blended";
      } else if (observation.seen_opaque) {
        live_text = "opaque";
      }
      rtv_count = observation.rtv_count;
      rt0_w = observation.rt0_w;
      rt0_h = observation.rt0_h;
      src_blend = observation.src_blend;
      dest_blend = observation.dest_blend;
    }
    manifest += std::format("0x{:08X} patch=\"{}\" flag={} material={} srv_max={} live={} rtvs={} rt0={}x{} "
                            "blend={}/{}\n",
                            hash, status, info.gbuffer_flag, info.material ? 1 : 0, srv_max, live_text, rtv_count,
                            rt0_w, rt0_h, src_blend, dest_blend);
  }
  {
    std::ofstream file(directory / "manifest.txt", std::ios::binary | std::ios::trunc);
    file << manifest;
  }
  uint32_t written = 0u;
  for (const auto& [hash, bytes] : bytecode) {
    std::ofstream file(directory / std::format("ps_0x{:08X}_orig.cso", hash), std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (file) ++written;
  }
  for (const auto& [hash, bytes] : patched) {
    std::ofstream file(directory / std::format("ps_0x{:08X}_patched.cso", hash), std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (file) ++written;
  }
  return written;
}

}  // namespace falcom_wrv
