#pragma once
#include <cstdint>
#include <shared_mutex>
#include <string_view>
#include <type_traits>
#include <d3d11.h>
#include "pt_rt12.hpp"
#include "../contract/shader_registry.hpp"
#include "../../../../utils/command_action.hpp"

// A74 forward reflections: export, glass binding (M2.3), character export (M3.1) and capture/replay (M4) of structurally
// eligible forward-env draws.
namespace falcom_world::rt12 {
// A74 M4.1: the capture writes the per-slot arrays through the ComPtr storage, so a ComPtr must be exactly a pointer.
static_assert(sizeof(Microsoft::WRL::ComPtr<ID3D11Buffer>) == sizeof(ID3D11Buffer*));
static_assert(contract::kForwardEnvMaxSrvSlot == kRt12ForwardSrvSlots);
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

    // A74 F1: role dispatch is structural. The bound pipeline's own traits say it samples t17; its census row carries
    // the G-buffer flag literal that says which consumer exists. F2 also reads the bound vertex shader's declared slots.
    auto* const shader_state = renodx::utils::shader::GetCurrentState(context.cmd_list);
    if (shader_state == nullptr) return {};
    bool patched = false;
    int32_t gbuffer_flag = -1;
    {
      const contract::ShaderTraits traits =
          contract::LookupPixelTraits(shader_state->stage_states[renodx::utils::shader::PIXEL_INDEX].pipeline.handle);
      if ((traits.flags & contract::kTraitForwardEnv) == 0u) return {};
      auto& registry = contract::Registry();
      std::shared_lock lock(registry.mutex);
      const auto row = registry.forward_env.find(traits.hash);
      if (row == registry.forward_env.end()) return {};
      gbuffer_flag = row->second.gbuffer_flag;
      if (const auto status = registry.forward_env_patch.find(traits.hash);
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
    // A74 F1: the flag literal decides the role. Anything else has no consumer and stays vanilla: no export, no bind.
    const uint32_t flag = static_cast<uint32_t>(gbuffer_flag);
    if ((blended ? (flag & contract::kForwardEnvGlassFlag) == 0u : (flag & contract::kForwardEnvCharacterFlag) == 0u)) {
      return {};
    }
    if (blended && !pt::PtForwardGlassOn()) return {};
    if (!blended && !pt::PtForwardCharactersOn()) return {};

    const uint32_t frame = g_state.frame.load();
    Rt12Shared& glass = r.water_reflection[r.forward_glass_slot];
    const bool consume = blended && r.forward_glass_frame == frame && glass.srv11.handle != 0u
                         && r.forward_lod_transparent.srv11.handle != 0u;
    // The export rule: the draw must write one target of the export size and no UAV. export_check is the eligibility
    // test (no D3D state change) and leaves RT0, its descs and the depth view for the opaque capture, so the output
    // merger is queried once. export_bind clears the target once per frame and binds it at u7 for the draw.
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv0;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> depth_target;
    D3D11_TEXTURE2D_DESC rtv0_texture_desc = {};
    D3D11_RENDER_TARGET_VIEW_DESC rtv0_view_desc = {};
    const auto export_check = [&](Rt12Shared* target) -> const char* {
      using Microsoft::WRL::ComPtr;
      ID3D11RenderTargetView* rtv_handles[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
      ID3D11UnorderedAccessView* uav_handles[D3D11_PS_CS_UAV_REGISTER_COUNT] = {};
      ID3D11DepthStencilView* depth_handle = nullptr;
      ctx->OMGetRenderTargetsAndUnorderedAccessViews(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv_handles, &depth_handle,
                                                     0u, D3D11_PS_CS_UAV_REGISTER_COUNT, uav_handles);
      ComPtr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
      ComPtr<ID3D11UnorderedAccessView> uavs[D3D11_PS_CS_UAV_REGISTER_COUNT];
      for (uint32_t i = 0u; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i) rtvs[i].Attach(rtv_handles[i]);
      for (uint32_t i = 0u; i < D3D11_PS_CS_UAV_REGISTER_COUNT; ++i) uavs[i].Attach(uav_handles[i]);
      depth_target.Attach(depth_handle);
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
      rtvs[0]->GetDesc(&rtv0_view_desc);
      rtv0_texture_desc = rtv0_desc;
      rtv0 = rtvs[0];
      return nullptr;
    };
    const auto export_bind = [&](Rt12Shared* target, uint32_t* target_frame) {
      auto* const uav = reinterpret_cast<ID3D11UnorderedAccessView*>(target->uav11.handle);  // NOLINT(performance-no-int-to-ptr)
      if (*target_frame != frame) {
        const UINT zeros[4] = {};
        ctx->ClearUnorderedAccessViewUint(uav, zeros);
        *target_frame = frame;
      }
      ctx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr, nullptr,
                                                    contract::kForwardEnvLodSlot, 1u, &uav, nullptr);
    };
    // A74 F4.0: pt_rt12.hpp RunPtTrace sets forward_reflection_frame once this frame's main trace has consumed the opaque export.
    const bool after_trace = !blended && r.forward_reflection_frame == frame;
    const char* skipped = nullptr;
    if (blended) {
      if (consume) {
        const reshade::api::resource_view views[2] = {glass.srv11, r.forward_lod_transparent.srv11};
        context.cmd_list->push_descriptors(
            reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0}, 0u,
            reshade::api::descriptor_table_update{
                {}, contract::kForwardEnvFrrSlot, 0u, 2u, reshade::api::descriptor_type::texture_shader_resource_view, views});
      } else {
        skipped = export_check(&r.forward_lod_transparent);
        if (skipped == nullptr) {
          export_bind(&r.forward_lod_transparent, &r.forward_lod_transparent_frame);
        }
      }
    } else {
      // A74 M4.1: snapshot this draw before export_bind binds our u7, so the capture reads only the game's state. F2: the
      // export rule runs first and only an exported draw is captured; a refusal is per draw, clears that draw's snapshot
      // and leaves `skipped = "capture"` for the panel. The per-frame reset runs before the export rule, so a refusal in
      // one frame does not keep every later frame off.
      if (r.forward_draw_frame != frame) {
        if (r.forward_draws.empty()) {
          r.forward_draws.resize(kRt12ForwardMaxDraws);
          r.forward_copies.resize(kRt12ForwardMaxDraws);
        }
        for (uint32_t i = 0u; i < r.forward_draw_count; ++i) {
          r.forward_draws[i] = {};
        }
        r.forward_draw_count = 0u;
        r.forward_draw_frame = frame;
        r.forward_capture_reason = "none";
        r.forward_capture_refused = 0u;
        r.forward_color_target.Reset();
        r.forward_depth_target.Reset();
      }
      skipped = (after_trace ? "after_trace" : export_check(&r.forward_lod_opaque));
      if (skipped == nullptr && r.forward_draw_count == kRt12ForwardMaxDraws) {
        r.forward_capture_reason = "overflow";
        ++r.forward_capture_refused;
        skipped = "capture";
      } else if (skipped == nullptr) {
        Rt12ForwardDraw& draw = r.forward_draws[r.forward_draw_count];
        Rt12ForwardCopies& copies = r.forward_copies[r.forward_draw_count];
        const bool first_capture = (r.forward_color_target == nullptr);
        ID3D11ClassInstance* vs_instances[1] = {};
        ID3D11ClassInstance* ps_instances[1] = {};
        UINT vs_instance_count = 1u, ps_instance_count = 1u;
        ctx->VSGetShader(draw.vertex_shader.GetAddressOf(), vs_instances, &vs_instance_count);
        ctx->PSGetShader(draw.pixel_shader.GetAddressOf(), ps_instances, &ps_instance_count);
        if (vs_instances[0] != nullptr) {
          vs_instances[0]->Release();
        }
        if (ps_instances[0] != nullptr) {
          ps_instances[0]->Release();
        }
        ctx->IAGetInputLayout(draw.input_layout.GetAddressOf());
        ctx->IAGetPrimitiveTopology(&draw.topology);
        ctx->IAGetVertexBuffers(0u, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, draw.vertex_buffers[0].GetAddressOf(),
                                draw.vertex_strides.data(), draw.vertex_offsets.data());
        ctx->IAGetIndexBuffer(draw.index_buffer.GetAddressOf(), &draw.index_format, &draw.index_offset);
        ctx->RSGetState(draw.rasterizer.GetAddressOf());
        draw.viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetViewports(&draw.viewport_count, draw.viewports.data());
        draw.scissor_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetScissorRects(&draw.scissor_count, draw.scissors.data());
        Microsoft::WRL::ComPtr<ID3D11DeviceContext1> ctx1;
        g_rt12->ctx11.As(&ctx1);
        if (ctx1) {
          ctx1->VSGetConstantBuffers1(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT,
                                      draw.constant_buffers[0][0].GetAddressOf(), draw.constant_first[0].data(),
                                      draw.constant_count[0].data());
          ctx1->PSGetConstantBuffers1(0u, D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT,
                                      draw.constant_buffers[1][0].GetAddressOf(), draw.constant_first[1].data(),
                                      draw.constant_count[1].data());
        }
        ctx->VSGetShaderResources(0u, kRt12ForwardSrvSlots, draw.shader_resources[0][0].GetAddressOf());
        ctx->PSGetShaderResources(0u, kRt12ForwardSrvSlots, draw.shader_resources[1][0].GetAddressOf());
        ctx->VSGetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, draw.samplers[0][0].GetAddressOf());
        ctx->PSGetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, draw.samplers[1][0].GetAddressOf());
        // A74 F2: only a declared slot at t32+ makes the 32-slot capture incomplete; stale bound SRVs above it are irrelevant
        // to the private replay and the PS is guaranteed below t32 by ForwardEnvIneligibility.
        const contract::ShaderTraits vs_traits = contract::LookupVertexTraits(
            shader_state->stage_states[renodx::utils::shader::VERTEX_INDEX].pipeline.handle);
        const char* reason = nullptr;
        if (vs_instance_count != 0u || ps_instance_count != 0u) {
          reason = "class_instances";
        } else if (vs_traits.cls == static_cast<uint8_t>(contract::VsClass::Unclassified)) {
          reason = "vs_unclassified";
        } else if (static_cast<uint32_t>(vs_traits.srv_end) > kRt12ForwardSrvSlots) {
          reason = "vs_srv_range";
        } else if (!depth_target) {
          reason = "targets";
        } else if (!first_capture) {
          if (rtv0.Get() != r.forward_color_target.Get() || depth_target.Get() != r.forward_depth_target.Get()) {
            reason = "targets";
          }
        } else {
          r.forward_color_target = rtv0;
          r.forward_depth_target = depth_target;
          r.forward_color_width = rtv0_texture_desc.Width;
          r.forward_color_height = rtv0_texture_desc.Height;
        }
        if constexpr (std::is_same_v<Arguments, renodx::utils::command_action::DrawIndexedArguments>) {
          draw.indexed = true;
          draw.count = context.arguments.index_count;
          draw.first = context.arguments.first_index;
          draw.vertex_offset = context.arguments.vertex_offset;
          draw.instance_count = context.arguments.instance_count;
          draw.first_instance = context.arguments.first_instance;
        } else {
          draw.count = context.arguments.vertex_count;
          draw.first = context.arguments.first_vertex;
          draw.instance_count = context.arguments.instance_count;
          draw.first_instance = context.arguments.first_instance;
        }
        // Copies are full-buffer CopyResource into DEFAULT storage; partial CB ranges are re-applied from the captured
        // first/count at bind time.
        const auto copy_buffer = [&](Microsoft::WRL::ComPtr<ID3D11Buffer>* storage, ID3D11Buffer* source,
                                     UINT bind_flags) -> bool {
          D3D11_BUFFER_DESC wanted = {};
          source->GetDesc(&wanted);
          wanted.Usage = D3D11_USAGE_DEFAULT;
          wanted.CPUAccessFlags = 0u;
          wanted.BindFlags = bind_flags;
          wanted.MiscFlags &= (D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS);
          D3D11_BUFFER_DESC existing = {};
          if (*storage) {
            (*storage)->GetDesc(&existing);
          }
          if (!*storage || existing.ByteWidth != wanted.ByteWidth || existing.BindFlags != wanted.BindFlags
              || existing.MiscFlags != wanted.MiscFlags || existing.StructureByteStride != wanted.StructureByteStride) {
            if (FAILED(g_rt12->device11->CreateBuffer(&wanted, nullptr, storage->ReleaseAndGetAddressOf()))) return false;
          }
          g_rt12->ctx11->CopyResource(storage->Get(), source);
          return true;
        };
        if (reason == nullptr) {
          for (uint32_t stage = 0u; stage < 2u; ++stage) {
            for (uint32_t slot = 0u; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
              if (!draw.constant_buffers[stage][slot]) continue;
              if (copy_buffer(&copies.constants[stage][slot], draw.constant_buffers[stage][slot].Get(),
                              D3D11_BIND_CONSTANT_BUFFER)) {
                draw.constant_buffers[stage][slot] = copies.constants[stage][slot];
              } else {
                reason = "snapshot";
              }
            }
          }
        }
        if (reason == nullptr) {
          for (uint32_t stage = 0u; stage < 2u; ++stage) {
            for (uint32_t slot = 0u; slot < kRt12ForwardSrvSlots; ++slot) {
              ID3D11ShaderResourceView* const view = draw.shader_resources[stage][slot].Get();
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
              if (resource) {
                resource.As(&buffer);
              }
              D3D11_BUFFER_DESC buffer_desc = {};
              if (buffer) {
                buffer->GetDesc(&buffer_desc);
              }
              if (!buffer || buffer_desc.Usage != D3D11_USAGE_DYNAMIC) continue;
              if (!copy_buffer(&copies.resources[stage][slot], buffer.Get(), D3D11_BIND_SHADER_RESOURCE)) {
                reason = "snapshot";
                continue;
              }
              Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> copied_view;
              if (FAILED(g_rt12->device11->CreateShaderResourceView(copies.resources[stage][slot].Get(), &view_desc,
                                                                    copied_view.GetAddressOf()))) {
                reason = "snapshot";
                continue;
              }
              draw.shader_resources[stage][slot] = copied_view;
            }
          }
        }
        if (reason == nullptr) {
          for (uint32_t slot = 0u; slot < D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT; ++slot) {
            ID3D11Buffer* const vertex_buffer = draw.vertex_buffers[slot].Get();
            if (vertex_buffer == nullptr) continue;
            D3D11_BUFFER_DESC buffer_desc = {};
            vertex_buffer->GetDesc(&buffer_desc);
            if (buffer_desc.Usage != D3D11_USAGE_DYNAMIC) continue;
            if (copy_buffer(&copies.vertices[slot], vertex_buffer, D3D11_BIND_VERTEX_BUFFER)) {
              draw.vertex_buffers[slot] = copies.vertices[slot];
            } else {
              reason = "snapshot";
            }
          }
          if (draw.index_buffer) {
            D3D11_BUFFER_DESC index_desc = {};
            draw.index_buffer->GetDesc(&index_desc);
            if (index_desc.Usage == D3D11_USAGE_DYNAMIC) {
              if (copy_buffer(&copies.indices, draw.index_buffer.Get(), D3D11_BIND_INDEX_BUFFER)) {
                draw.index_buffer = copies.indices;
              } else {
                reason = "snapshot";
              }
            }
          }
        }
        if (reason == nullptr && first_capture) {
          const D3D11_DEPTH_STENCIL_DESC depth_desc = {
              .DepthEnable = TRUE, .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO, .DepthFunc = D3D11_COMPARISON_EQUAL,
              .StencilEnable = FALSE};
          if (!r.forward_equal_depth
              && FAILED(g_rt12->device11->CreateDepthStencilState(&depth_desc, r.forward_equal_depth.GetAddressOf()))) {
            reason = "resources";
          }
          D3D11_BLEND_DESC opaque_desc = {};
          opaque_desc.RenderTarget[0] = {
              .BlendEnable = FALSE, .SrcBlend = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_ZERO, .BlendOp = D3D11_BLEND_OP_ADD,
              .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlendAlpha = D3D11_BLEND_ZERO, .BlendOpAlpha = D3D11_BLEND_OP_ADD,
              .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL};
          if (!r.forward_opaque_blend
              && FAILED(g_rt12->device11->CreateBlendState(&opaque_desc, r.forward_opaque_blend.GetAddressOf()))) {
            reason = "resources";
          }
          D3D11_BLEND_DESC add_desc = {};
          add_desc.RenderTarget[0] = {.BlendEnable = TRUE,
                                      .SrcBlend = D3D11_BLEND_ONE,
                                      .DestBlend = D3D11_BLEND_ONE,
                                      .BlendOp = D3D11_BLEND_OP_ADD,
                                      .SrcBlendAlpha = D3D11_BLEND_ZERO,
                                      .DestBlendAlpha = D3D11_BLEND_ONE,
                                      .BlendOpAlpha = D3D11_BLEND_OP_ADD,
                                      .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN
                                                               | D3D11_COLOR_WRITE_ENABLE_BLUE};
          if (!r.forward_add_blend
              && FAILED(g_rt12->device11->CreateBlendState(&add_desc, r.forward_add_blend.GetAddressOf()))) {
            reason = "resources";
          }
          const D3D11_RASTERIZER_DESC fullscreen_desc = {
              .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE};
          if (!r.forward_fullscreen_raster
              && FAILED(g_rt12->device11->CreateRasterizerState(&fullscreen_desc, r.forward_fullscreen_raster.GetAddressOf()))) {
            reason = "resources";
          }
#if defined(__world_bvh_blit_vs_EMBED_FILE) && defined(__world_forward_delta_EMBED_FILE)
          if (!r.forward_delta_vs
              && FAILED(g_rt12->device11->CreateVertexShader(__world_bvh_blit_vs.data(), __world_bvh_blit_vs.size(), nullptr,
                                                             r.forward_delta_vs.GetAddressOf()))) {
            reason = "resources";
          }
          if (!r.forward_delta_ps
              && FAILED(g_rt12->device11->CreatePixelShader(__world_forward_delta.data(), __world_forward_delta.size(), nullptr,
                                                            r.forward_delta_ps.GetAddressOf()))) {
            reason = "resources";
          }
#else
          reason = "resources";
#endif
          if (!r.forward_context_state) {
            if (!g_rt12->device11_1) {
              reason = "resources";
            } else {
              D3D_FEATURE_LEVEL level = g_rt12->device11->GetFeatureLevel();
              if (FAILED(g_rt12->device11_1->CreateDeviceContextState(
                      ((g_rt12->device11->GetCreationFlags() & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0u
                           ? D3D11_1_CREATE_DEVICE_CONTEXT_STATE_SINGLETHREADED
                           : 0u),
                      &level, 1u, D3D11_SDK_VERSION, __uuidof(ID3D11Device), nullptr,
                      r.forward_context_state.GetAddressOf()))) {
                reason = "resources";
              }
            }
          }
          D3D11_TEXTURE2D_DESC existing_desc = {};
          if (r.forward_replay_textures[0]) {
            r.forward_replay_textures[0]->GetDesc(&existing_desc);
          }
          if (!r.forward_replay_textures[0] || existing_desc.Width != r.forward_color_width
              || existing_desc.Height != r.forward_color_height || r.forward_replay_format != rtv0_view_desc.Format) {
            const D3D11_TEXTURE2D_DESC replay_desc = {
                .Width = r.forward_color_width,
                .Height = r.forward_color_height,
                .MipLevels = 1u,
                .ArraySize = 1u,
                .Format = rtv0_view_desc.Format,
                .SampleDesc = {1u, 0u},
                .Usage = D3D11_USAGE_DEFAULT,
                .BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE};
            for (uint32_t i = 0u; i < 2u; ++i) {
              r.forward_replay_targets[i].Reset();
              r.forward_replay_views[i].Reset();
              r.forward_replay_textures[i].Reset();
              if (FAILED(g_rt12->device11->CreateTexture2D(&replay_desc, nullptr, r.forward_replay_textures[i].GetAddressOf()))
                  || FAILED(g_rt12->device11->CreateRenderTargetView(r.forward_replay_textures[i].Get(), nullptr,
                                                                     r.forward_replay_targets[i].GetAddressOf()))
                  || FAILED(g_rt12->device11->CreateShaderResourceView(r.forward_replay_textures[i].Get(), nullptr,
                                                                       r.forward_replay_views[i].GetAddressOf()))) {
                reason = "resources";
              }
            }
            r.forward_replay_format = rtv0_view_desc.Format;
          }
        }
        if (reason == nullptr) {
          ++r.forward_draw_count;
          export_bind(&r.forward_lod_opaque, &r.forward_lod_opaque_frame);
        } else {
          draw = {};
          r.forward_capture_reason = reason;
          ++r.forward_capture_refused;
          skipped = "capture";
        }
      }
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
        pt::g_pt_panel.forward_skip_capture = 0u;
        pt::g_pt_panel.forward_skip_late = 0u;
      }
      if (!blended && !after_trace) {
        pt::g_pt_panel.forward_captured = r.forward_draw_count;
        pt::g_pt_panel.forward_capture_refused = r.forward_capture_refused;
        pt::g_pt_panel.forward_capture_reason = r.forward_capture_reason;
      }
      if (blended && consume) {
        ++pt::g_pt_panel.forward_glass_binds;
      } else if (skipped == nullptr) {
        if (blended) {
          ++pt::g_pt_panel.forward_glass_exports;
        } else {
          ++pt::g_pt_panel.forward_char_exports;
        }
      } else if (after_trace) {
        ++pt::g_pt_panel.forward_skip_late;
      } else if (std::string_view(skipped) == "size") {
        ++pt::g_pt_panel.forward_skip_size;
      } else if (std::string_view(skipped) == "uav") {
        ++pt::g_pt_panel.forward_skip_uav;
      } else if (std::string_view(skipped) == "capture") {
        ++pt::g_pt_panel.forward_skip_capture;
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

// A74 M4.2: called from the lighting hook after RunPtTrace. Replays this frame's captured opaque forward-env draws twice in a
// private context state and adds (PT - cube) into their RT0 where FRR_char is valid; the game's D3D11 state is swapped back.
inline void RunPtForwardReplay(reshade::api::command_list* cmd_list) {
  using Microsoft::WRL::ComPtr;
  // 1. Gates: one replay per published trace, on the immediate context that captured the draws.
  if (!g_rt12 || g_rt12->device != cmd_list->get_device()) return;
  Rt12State& s = *g_rt12;
  if (reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()) != s.ctx11.Get()) {  // NOLINT(performance-no-int-to-ptr)
    return;
  }
  Rt12PtState& r = s.path_trace;
  const uint32_t frame = g_state.frame.load();
  if (r.forward_replay_frame != frame || r.forward_reflection_frame != frame) return;
  // 2. What the PT pass binds instead of the cube: this frame's FRR_char and the opaque export of the same size.
  auto* const frr = reinterpret_cast<ID3D11ShaderResourceView*>(
      r.forward_reflection[r.forward_reflection_slot].srv11.handle);  // NOLINT(performance-no-int-to-ptr)
  auto* const lod = reinterpret_cast<ID3D11ShaderResourceView*>(
      r.forward_lod_opaque.srv11.handle);  // NOLINT(performance-no-int-to-ptr)
  if (frr == nullptr || lod == nullptr) return;
  ComPtr<ID3D11DeviceContext1> context;
  if (FAILED(s.ctx11.As(&context))) return;
  const uint32_t replay_count = r.forward_draw_count;
  // 3. Swap in the private state; swapping back below restores the game's full D3D11 state byte for byte.
  ComPtr<ID3DDeviceContextState> previous;
  context->SwapDeviceContextState(r.forward_context_state.Get(), previous.GetAddressOf());
  // 4. The delta is PT - cube over the whole target, so both replays start from zero.
  const FLOAT zeros[4] = {};
  context->ClearRenderTargetView(r.forward_replay_targets[0].Get(), zeros);
  context->ClearRenderTargetView(r.forward_replay_targets[1].Get(), zeros);
  // 5. Both passes replay every captured draw with depth EQUAL and no depth write: pass 0 the cube (t49/t50 unbound),
  // pass 1 FRR_char at t49 and the opaque export at t50.
  ID3D11RenderTargetView* const replay_targets[2] = {r.forward_replay_targets[0].Get(), r.forward_replay_targets[1].Get()};
  ID3D11ShaderResourceView* const frr_views[2] = {frr, lod};
  ID3D11ShaderResourceView* const cube_views[2] = {};
  for (uint32_t pass = 0u; pass < 2u; ++pass) {
    context->OMSetRenderTargets(1u, &replay_targets[pass], r.forward_depth_target.Get());
    context->OMSetDepthStencilState(r.forward_equal_depth.Get(), 0u);
    context->OMSetBlendState(r.forward_opaque_blend.Get(), nullptr, 0xFFFFFFFFu);
    for (uint32_t i = 0u; i < replay_count; ++i) {
      const Rt12ForwardDraw& draw = r.forward_draws[i];
      ID3D11Buffer* vertex_buffers[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT] = {};
      ID3D11ShaderResourceView* shader_resources[2][kRt12ForwardSrvSlots] = {};
      ID3D11SamplerState* samplers[2][D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT] = {};
      for (uint32_t slot = 0u; slot < D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT; ++slot) {
        vertex_buffers[slot] = draw.vertex_buffers[slot].Get();
      }
      for (uint32_t stage = 0u; stage < 2u; ++stage) {
        for (uint32_t slot = 0u; slot < kRt12ForwardSrvSlots; ++slot) {
          shader_resources[stage][slot] = draw.shader_resources[stage][slot].Get();
        }
        for (uint32_t slot = 0u; slot < D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; ++slot) {
          samplers[stage][slot] = draw.samplers[stage][slot].Get();
        }
      }
      context->IASetInputLayout(draw.input_layout.Get());
      context->IASetPrimitiveTopology(draw.topology);
      context->IASetVertexBuffers(0u, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, vertex_buffers,
                                  draw.vertex_strides.data(), draw.vertex_offsets.data());
      context->IASetIndexBuffer(draw.index_buffer.Get(), draw.index_format, draw.index_offset);
      context->VSSetShader(draw.vertex_shader.Get(), nullptr, 0u);
      context->PSSetShader(draw.pixel_shader.Get(), nullptr, 0u);
      context->RSSetState(draw.rasterizer.Get());
      context->RSSetViewports(draw.viewport_count, draw.viewports.data());
      context->RSSetScissorRects(draw.scissor_count, draw.scissors.data());
      // The captured first/count restore a partial range; a whole-buffer binding takes the plain call.
      for (uint32_t stage = 0u; stage < 2u; ++stage) {
        for (uint32_t slot = 0u; slot < D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT; ++slot) {
          ID3D11Buffer* const buffer = draw.constant_buffers[stage][slot].Get();
          UINT first = draw.constant_first[stage][slot];
          UINT count = draw.constant_count[stage][slot];
          if (stage == 0u) {
            if (first == 0u) {
              context->VSSetConstantBuffers(slot, 1u, &buffer);
            } else {
              context->VSSetConstantBuffers1(slot, 1u, &buffer, &first, &count);
            }
          } else {
            if (first == 0u) {
              context->PSSetConstantBuffers(slot, 1u, &buffer);
            } else {
              context->PSSetConstantBuffers1(slot, 1u, &buffer, &first, &count);
            }
          }
        }
      }
      context->VSSetShaderResources(0u, kRt12ForwardSrvSlots, shader_resources[0]);
      context->PSSetShaderResources(0u, kRt12ForwardSrvSlots, shader_resources[1]);
      context->VSSetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers[0]);
      context->PSSetSamplers(0u, D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT, samplers[1]);
      ID3D11ShaderResourceView* const* const views = (pass == 0u ? cube_views : frr_views);
      context->PSSetShaderResources(contract::kForwardEnvFrrSlot, 2u, views);
      if (draw.indexed) {
        context->DrawIndexedInstanced(draw.count, draw.instance_count, draw.first, draw.vertex_offset, draw.first_instance);
      } else {
        context->DrawInstanced(draw.count, draw.instance_count, draw.first, draw.first_instance);
      }
    }
  }
  // 6. Delta: add (PT replay - cube replay) into RT0 where FRR_char is valid. The add blend writes RGB only and the shader
  // discards elsewhere, so untouched pixels and alpha keep their exact bits.
  ID3D11RenderTargetView* const color_target = r.forward_color_target.Get();
  context->OMSetRenderTargets(1u, &color_target, nullptr);
  context->OMSetBlendState(r.forward_add_blend.Get(), nullptr, 0xFFFFFFFFu);
  context->OMSetDepthStencilState(nullptr, 0u);
  context->RSSetState(r.forward_fullscreen_raster.Get());
  const D3D11_VIEWPORT viewport = {0.f, 0.f, static_cast<float>(r.forward_color_width),
                                   static_cast<float>(r.forward_color_height), 0.f, 1.f};
  context->RSSetViewports(1u, &viewport);
  context->IASetInputLayout(nullptr);
  context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  context->VSSetShader(r.forward_delta_vs.Get(), nullptr, 0u);
  context->PSSetShader(r.forward_delta_ps.Get(), nullptr, 0u);
  ID3D11ShaderResourceView* const delta_views[3] = {r.forward_replay_views[0].Get(), r.forward_replay_views[1].Get(), frr};
  context->PSSetShaderResources(0u, 3u, delta_views);
  context->Draw(3u, 0u);
  // 7. Swap back: ClearState drops every binding of the private state, then the game's state returns as it was.
  context->ClearState();
  context->SwapDeviceContextState(previous.Get(), nullptr);
  // 8. Release this frame's captures: the replay keeps no game reference past this call.
  for (uint32_t i = 0u; i < replay_count; ++i) {
    r.forward_draws[i] = {};
  }
  r.forward_draw_count = 0u;
  r.forward_color_target.Reset();
  r.forward_depth_target.Reset();
  r.forward_replay_frame = UINT32_MAX;
  // 9. Panel counts only, after every D3D call (lock rule).
  {
    std::lock_guard lock(pt::g_pt_panel_mutex);
    pt::g_pt_panel.forward_replayed = replay_count;
    pt::g_pt_panel.forward_replay_frame_seen = frame;
  }
}
}  // namespace falcom_world::rt12
