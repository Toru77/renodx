#pragma once
#include <cstdint>
#include <shared_mutex>
#include <string_view>
#include <type_traits>
#include <d3d11.h>
#include "pt_rt12.hpp"
#include "../contract/shader_registry.hpp"
#include "../../../../utils/command_action.hpp"

// A74 forward reflections: export, glass binding (M2.3), character export (M3.1) and capture/replay (M4) of allowlisted
// forward-env draws.
namespace falcom_world::rt12 {
struct ForwardEnvDrawCallback {
  template <typename Arguments>
  renodx::utils::command_action::CallbackResult<renodx::utils::command_action::CommandContext<Arguments>>
  Record(renodx::utils::command_action::CommandContext<Arguments>& context) const {
    if (context.cmd_list == nullptr) return {};
    if (!pt::PtRequested()) return {};
    if (!g_rt12 || g_rt12->device != context.cmd_list->get_device()) return {};
    if (g_rt12->failed || g_rt12->stuck) return {};
    auto* const ctx = reinterpret_cast<ID3D11DeviceContext*>(context.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
    if (ctx != g_rt12->ctx11.Get()) return {};
    Rt12PtState& r = g_rt12->path_trace;
    if (!r.created) return {};

    bool patched = false;
    {
      auto& registry = contract::Registry();
      std::shared_lock lock(registry.mutex);
      if (const auto status = registry.forward_env_patch.find(context.matched_shader_hash);
          status != registry.forward_env_patch.end()) {
        patched = std::string_view(status->second).starts_with("patched");
      }
    }
    if (!patched) return {};

    Microsoft::WRL::ComPtr<ID3D11BlendState> blend;
    FLOAT blend_factor[4] = {};
    UINT sample_mask = 0u;
    ctx->OMGetBlendState(blend.GetAddressOf(), blend_factor, &sample_mask);
    D3D11_BLEND_DESC blend_desc = {};
    if (blend) {
      blend->GetDesc(&blend_desc);
    }
    // A74 M2.3: a null blend state is opaque. Glass is the blended draws; opaque exports serve the character replay (M3.1).
    const bool blended = blend && blend_desc.RenderTarget[0].BlendEnable;
    if (blended && !pt::PtForwardGlassOn()) return {};
    if (!blended && !pt::PtForwardCharactersOn()) return {};

    const uint32_t frame = g_state.frame.load();
    Rt12Shared& glass = r.water_reflection[r.forward_glass_slot];
    const bool consume = blended && r.forward_glass_frame == frame && glass.srv11.handle != 0u
                         && r.forward_lod_transparent.srv11.handle != 0u;
    // The export rule: the draw must write one target of the export size and no UAV; the target is cleared once per frame
    // and bound at u7 for the draw. Returns nullptr when the export is bound, else the skip reason for the panel.
    const auto export_to = [&](Rt12Shared* target, uint32_t* target_frame) -> const char* {
      using Microsoft::WRL::ComPtr;
      ID3D11RenderTargetView* rtv_handles[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11UnorderedAccessView* uav_handles[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
      ctx->OMGetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv_handles, nullptr, 0u,
                                                     D3D11_PS_CS_UAV_REGISTER_COUNT, uav_handles);
      ComPtr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
      ComPtr<ID3D11UnorderedAccessView> uavs[D3D11_PS_CS_UAV_REGISTER_COUNT];
      for (uint32_t i = 0u; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) rtvs[i].Attach(rtv_handles[i]);
      for (uint32_t i = 0u; i < D3D11_PS_CS_UAV_REGISTER_COUNT; ++i) uavs[i].Attach(uav_handles[i]);
      uint32_t target_count = 0u;
      for (uint32_t i = 0u; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) {
        if (rtvs[i]) target_count = i + 1u;
      }
      if (target_count > contract::kForwardEnvLodSlot) return "targets";
      if (!rtvs[0]) return "targets";
      for (const ComPtr<ID3D11UnorderedAccessView>& uav : uavs) {
        if (uav) return "uav";
      }
      ComPtr<ID3D11Resource> rtv0_resource;
      rtvs[0]->GetResource(rtv0_resource.GetAddressOf());
      ComPtr<ID3D11Texture2D> rtv0_texture;
      if (rtv0_resource) {
        rtv0_resource.As(&rtv0_texture);
      }
      D3D11_TEXTURE2D_DESC rtv0_desc = {};
      if (rtv0_texture) {
        rtv0_texture->GetDesc(&rtv0_desc);
      }
      if (rtv0_desc.Width != target->width || rtv0_desc.Height != target->height) return "size";
      if (target->uav11.handle == 0u) return "targets";
      auto* const uav = reinterpret_cast<ID3D11UnorderedAccessView*>(target->uav11.handle);  // NOLINT(performance-no-int-to-ptr)
      if (*target_frame != frame) {
        const UINT zeros[4] = {};
        ctx->ClearUnorderedAccessViewUint(uav, zeros);
        *target_frame = frame;
      }
      ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr,
                                                    contract::kForwardEnvLodSlot, 1u, &uav, nullptr);
      return nullptr;
    };
    const char* skipped = nullptr;
    if (blended) {
      if (consume) {
        const reshade::api::resource_view views[2] = {glass.srv11, r.forward_lod_transparent.srv11};
        context.cmd_list->push_descriptors(
            reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0}, 0u,
            reshade::api::descriptor_table_update{
                {}, contract::kForwardEnvFrrSlot, 0u, 2u, reshade::api::descriptor_type::texture_shader_resource_view, views});
      } else {
        skipped = export_to(&r.forward_lod_transparent, &r.forward_lod_transparent_frame);
      }
    } else {
      skipped = export_to(&r.forward_lod_opaque, &r.forward_lod_opaque_frame);
    }
    // Counts are per frame, so the panel reports this frame's forward draws: the first one zeroes them.
    {
      std::lock_guard lock(pt::g_pt_panel_mutex);
      if (pt::g_pt_panel.forward_frame != frame) {
        pt::g_pt_panel.forward_frame = frame;
        pt::g_pt_panel.forward_glass_exports = 0u;
        pt::g_pt_panel.forward_glass_binds = 0u;
        pt::g_pt_panel.forward_char_exports = 0u;
        pt::g_pt_panel.forward_skip_targets = 0u;
        pt::g_pt_panel.forward_skip_size = 0u;
        pt::g_pt_panel.forward_skip_uav = 0u;
      }
      if (blended && consume) {
        ++pt::g_pt_panel.forward_glass_binds;
      } else if (skipped == nullptr) {
        if (blended) {
          ++pt::g_pt_panel.forward_glass_exports;
        } else {
          ++pt::g_pt_panel.forward_char_exports;
        }
      } else if (std::string_view(skipped) == "size") {
        ++pt::g_pt_panel.forward_skip_size;
      } else if (std::string_view(skipped) == "uav") {
        ++pt::g_pt_panel.forward_skip_uav;
      } else {
        ++pt::g_pt_panel.forward_skip_targets;
      }
    }
    // The draw is replayed with this push, so the unbind follows it.
    if (blended && consume) {
      return {.post_callback = [](renodx::utils::command_action::CommandContext<Arguments>& post_context, const void*) {
        const reshade::api::resource_view empty[2] = {};
        post_context.cmd_list->push_descriptors(
            reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0}, 0u,
            reshade::api::descriptor_table_update{
                {}, contract::kForwardEnvFrrSlot, 0u, 2u, reshade::api::descriptor_type::texture_shader_resource_view, empty});
      }};
    }
    if (skipped != nullptr) return {};
    return {.post_callback = [](renodx::utils::command_action::CommandContext<Arguments>& post_context, const void*) {
      auto* const post_ctx = reinterpret_cast<ID3D11DeviceContext*>(post_context.cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
      ID3D11UnorderedAccessView* const none = nullptr;
      post_ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr,
                                                         contract::kForwardEnvLodSlot, 1u, &none, nullptr);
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
}  // namespace falcom_world::rt12
