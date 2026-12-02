#pragma once

// Frame generation M3: the inputs frame generation needs from the D3D11 frame, copied into textures shared with the
// presenter device. The HUD-less image replays the game's final composite draw on the scene as it was before the UI,
// with the final pass's own shader and constants (the companion's in HDR) still bound, so it is encoded exactly like the
// back buffer. Depth and motion are the internal-resolution GBuffer inputs. Runs only while the presenter is engaged.

#include <include/reshade.hpp>

#include <Windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <shared_mutex>

#include "../../../utils/state.hpp"
#include "./framegen_passthrough.hpp"
#include <embed/framegen_depth_convert.h>

namespace falcom_framegen::inputs {

// (Re)creates a shared input when its size or format changed; the presenter opens the new texture at its next present.
// A failed creation is not retried until the size or format changes. Caller holds g_state.mutex.
inline HRESULT EnsureSharedInput(passthrough::SharedInput* input, uint32_t width, uint32_t height, DXGI_FORMAT format,
                                 UINT bind_flags) {
  auto& state = passthrough::g_state;
  if (input->width == width && input->height == height && input->format == format
      && (input->texture != nullptr || FAILED(input->create_hr))) {
    return input->create_hr;
  }
  // The presenter may still have the old texture in flight.
  if (input->texture12 != nullptr) {
    WaitPresenterIdle(&state.presenter);
  }
  *input = {};
  state.inputs.generation += 1u;
  input->width = width;
  input->height = height;
  input->format = format;
  input->create_hr = CreateSharedTexture11(state.device11.Get(), width, height, format, bind_flags, &input->texture, &input->handle);
  if (FAILED(input->create_hr)) {
    input->texture.Reset();
    input->handle.reset();
  }
  return input->create_hr;
}

// Copies this frame's pre-UI scene (the tonemap output), depth and motion. Runs at the first draw after the tonemap,
// when all three are final, or at present when no draw followed. Caller holds g_state.mutex.
inline void CopyPendingInputs() {
  auto& state = passthrough::g_state;
  auto& inputs = state.inputs;
  inputs.copy_pending = false;
  ID3D11DeviceContext4* const context = state.context11.Get();
  context->Wait(state.consumed_fence11.Get(), state.presenter.frame_fence_value);
  const auto record_failure = [&state](const char* what, HRESULT hr) {
    state.status.inputs_hr = static_cast<uint32_t>(hr);
    state.status.inputs_failure = what;
  };
  Microsoft::WRL::ComPtr<ID3D11Texture2D> scene;
  if (inputs.tonemap_target != nullptr && SUCCEEDED(inputs.tonemap_target.As(&scene))) {
    D3D11_TEXTURE2D_DESC scene_desc = {};
    scene->GetDesc(&scene_desc);
    D3D11_TEXTURE2D_DESC copy_desc = {};
    if (inputs.scene_copy != nullptr) {
      inputs.scene_copy->GetDesc(&copy_desc);
    }
    if (inputs.scene_copy == nullptr || copy_desc.Width != scene_desc.Width || copy_desc.Height != scene_desc.Height
        || copy_desc.Format != scene_desc.Format || copy_desc.MipLevels != scene_desc.MipLevels
        || copy_desc.ArraySize != scene_desc.ArraySize) {
      D3D11_TEXTURE2D_DESC new_desc = scene_desc;
      new_desc.Usage = D3D11_USAGE_DEFAULT;
      new_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      new_desc.CPUAccessFlags = 0u;
      new_desc.MiscFlags = 0u;
      inputs.scene_copy_srv.Reset();
      const HRESULT hr = state.device11->CreateTexture2D(&new_desc, nullptr, inputs.scene_copy.ReleaseAndGetAddressOf());
      if (FAILED(hr)) {
        inputs.scene_copy.Reset();
        record_failure("create scene copy", hr);
      }
    }
    if (inputs.scene_copy != nullptr) {
      context->CopyResource(inputs.scene_copy.Get(), scene.Get());
    }
  }
  const auto copy_input = [&](const Microsoft::WRL::ComPtr<ID3D11Resource>& source, passthrough::SharedInput* input,
                              const char* what) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> source_texture;
    if (source == nullptr || FAILED(source.As(&source_texture))) return;
    D3D11_TEXTURE2D_DESC source_desc = {};
    source_texture->GetDesc(&source_desc);
    const HRESULT hr = EnsureSharedInput(input, source_desc.Width, source_desc.Height, source_desc.Format,
                                         D3D11_BIND_SHADER_RESOURCE);
    if (FAILED(hr)) {
      record_failure(what, hr);
      return;
    }
    // Whole subresource 0 at (0, 0): the only copy D3D11 allows from a depth-stencil resource.
    context->CopySubresourceRegion(input->texture.Get(), 0u, 0u, 0u, 0u, source_texture.Get(), 0u, nullptr);
  };
  // Depth-stencil formats (D24S8, D32S8) cannot be shared with D3D12, so the depth is converted to R32_FLOAT by a
  // compute pass reading the game's own depth view. Compute state is saved and restored around it.
  if (inputs.pending_depth_srv != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
    inputs.pending_depth_srv->GetResource(depth_resource.GetAddressOf());
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
    HRESULT hr = depth_resource.As(&depth_texture);
    D3D11_TEXTURE2D_DESC depth_desc = {};
    if (SUCCEEDED(hr)) {
      depth_texture->GetDesc(&depth_desc);
      hr = EnsureSharedInput(&inputs.depth, depth_desc.Width, depth_desc.Height, DXGI_FORMAT_R32_FLOAT,
                             static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS));
    }
    Microsoft::WRL::ComPtr<ID3D11Resource> uav_resource;
    if (SUCCEEDED(hr) && inputs.depth_uav != nullptr) {
      inputs.depth_uav->GetResource(uav_resource.GetAddressOf());
    }
    if (SUCCEEDED(hr) && uav_resource.Get() != static_cast<ID3D11Resource*>(inputs.depth.texture.Get())) {
      hr = state.device11->CreateUnorderedAccessView(inputs.depth.texture.Get(), nullptr, inputs.depth_uav.ReleaseAndGetAddressOf());
    }
    if (SUCCEEDED(hr) && inputs.depth_convert_cs == nullptr) {
      hr = state.device11->CreateComputeShader(__framegen_depth_convert.data(), __framegen_depth_convert.size(), nullptr,
                                               inputs.depth_convert_cs.ReleaseAndGetAddressOf());
    }
    if (SUCCEEDED(hr)) {
      ID3D11ComputeShader* game_cs = nullptr;
      context->CSGetShader(&game_cs, nullptr, nullptr);
      ID3D11ShaderResourceView* game_cs_srv = nullptr;
      context->CSGetShaderResources(0u, 1u, &game_cs_srv);
      ID3D11UnorderedAccessView* game_cs_uav = nullptr;
      context->CSGetUnorderedAccessViews(0u, 1u, &game_cs_uav);
      ID3D11ShaderResourceView* const depth_srv = inputs.pending_depth_srv.Get();
      ID3D11UnorderedAccessView* const depth_uav = inputs.depth_uav.Get();
      context->CSSetShader(inputs.depth_convert_cs.Get(), nullptr, 0u);
      context->CSSetShaderResources(0u, 1u, &depth_srv);
      context->CSSetUnorderedAccessViews(0u, 1u, &depth_uav, nullptr);
      context->Dispatch((depth_desc.Width + 7u) / 8u, (depth_desc.Height + 7u) / 8u, 1u);
      context->CSSetShader(game_cs, nullptr, 0u);
      context->CSSetShaderResources(0u, 1u, &game_cs_srv);
      context->CSSetUnorderedAccessViews(0u, 1u, &game_cs_uav, nullptr);
      if (game_cs != nullptr) {
        game_cs->Release();
      }
      if (game_cs_srv != nullptr) {
        game_cs_srv->Release();
      }
      if (game_cs_uav != nullptr) {
        game_cs_uav->Release();
      }
      state.status.depth_source_format = depth_desc.Format;
    } else {
      record_failure("convert depth", hr);
    }
  }
  copy_input(inputs.pending_motion, &inputs.motion, "share motion");
  inputs.pending_depth_srv.Reset();
  inputs.pending_motion.Reset();
  state.status.depth_width = inputs.depth.width;
  state.status.depth_height = inputs.depth.height;
  state.status.depth_format = inputs.depth.format;
  state.status.motion_width = inputs.motion.width;
  state.status.motion_height = inputs.motion.height;
  state.status.motion_format = inputs.motion.format;
}

// Called by the game's tonemap hook (addon.cpp OnBeforeTonemapDraw) before the tonemap draw runs: records its render
// target (the scene before the UI) and this frame's depth view and motion resource. The copies run once the tonemap drew.
inline void OnTonemapDraw(reshade::api::command_list* cmd_list, reshade::api::resource_view depth_view, reshade::api::resource motion) {
  if (passthrough::g_presenter_enabled < 0.5f) return;
  reshade::api::device* const device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  // The copies use the immediate context; a tonemap recorded on a deferred context is not handled.
  auto* const native_context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (native_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  renodx::utils::state::CommandListStateCache state_cache;
  const reshade::api::resource_view target_view = renodx::utils::state::GetRenderTarget(cmd_list, 0u, &state_cache);
  if (target_view.handle == 0u) return;
  const reshade::api::resource target = device->get_resource_from_view(target_view);
  const uint32_t tonemap_hash =
      renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader, &state_cache);
  auto& state = passthrough::g_state;
  const std::unique_lock lock(state.mutex);
  if (state.presenter.swapchain == nullptr) return;
  auto& inputs = state.inputs;
  inputs.tonemap_target = reinterpret_cast<ID3D11Resource*>(target.handle);  // NOLINT(performance-no-int-to-ptr)
  inputs.pending_depth_srv = reinterpret_cast<ID3D11ShaderResourceView*>(depth_view.handle);  // NOLINT(performance-no-int-to-ptr)
  inputs.pending_motion = reinterpret_cast<ID3D11Resource*>(motion.handle);  // NOLINT(performance-no-int-to-ptr)
  inputs.tonemap_hash = tonemap_hash;
  inputs.copy_pending = true;
  inputs.final_seen = false;
  inputs.draws_after_final = 0u;
  passthrough::g_after_tonemap.store(true, std::memory_order_relaxed);
}

// Every draw after the tonemap: runs the pending copies, and records the final composite draw (it writes the back
// buffer and reads the tonemap target at t0) so present can replay it. A draw after it cancels the replay.
inline void RecordDrawAfterTonemap(reshade::api::command_list* cmd_list, const passthrough::DrawArgs& args) {
  if (passthrough::g_presenter_enabled < 0.5f || !passthrough::g_after_tonemap.load(std::memory_order_relaxed)) return;
  reshade::api::device* const device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  auto* const native_context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (native_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  renodx::utils::state::CommandListStateCache state_cache;
  const uint32_t pixel_hash =
      renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader, &state_cache);
  const reshade::api::resource_view target_view = renodx::utils::state::GetRenderTarget(cmd_list, 0u, &state_cache);
  const reshade::api::resource_view source_view = renodx::utils::state::GetBoundResourceView(
      cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, 0u, 0u, &state_cache);
  uint64_t target = 0u;
  if (target_view.handle != 0u) {
    target = device->get_resource_from_view(target_view).handle;
  }
  uint64_t source = 0u;
  if (source_view.handle != 0u) {
    source = device->get_resource_from_view(source_view).handle;
  }
  auto& state = passthrough::g_state;
  const std::unique_lock lock(state.mutex);
  if (state.presenter.swapchain == nullptr) return;
  auto& inputs = state.inputs;
  const auto tonemap_target = reinterpret_cast<uint64_t>(inputs.tonemap_target.Get());
  // Depending on add-on callback order, the tonemap draw itself can arrive here after its hook ran: it is skipped.
  if (pixel_hash == inputs.tonemap_hash && target == tonemap_target) return;
  if (inputs.copy_pending) {
    CopyPendingInputs();
  }
  const bool final_candidate = target != 0u && target == reinterpret_cast<uint64_t>(state.back_buffer11) && source == tonemap_target;
  if (final_candidate) {
    inputs.final_seen = true;
    inputs.final_args = args;
    inputs.draws_after_final = 0u;
  } else if (inputs.final_seen) {
    inputs.draws_after_final += 1u;
  }
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
                   uint32_t first_instance) {
  RecordDrawAfterTonemap(cmd_list, {.indexed = false,
                                    .count = vertex_count,
                                    .instance_count = instance_count,
                                    .first = first_vertex,
                                    .vertex_offset = 0,
                                    .first_instance = first_instance});
  return false;
}

inline bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  RecordDrawAfterTonemap(cmd_list, {.indexed = true,
                                    .count = index_count,
                                    .instance_count = instance_count,
                                    .first = first_index,
                                    .vertex_offset = vertex_offset,
                                    .first_instance = first_instance});
  return false;
}

// The present event (before ReShade renders its effects, before reshade_present). The final draw's native state is
// still bound: its shader, constants, samplers and geometry. Only RTV0 and PS t0 are swapped for the replay, then
// restored; the replay writes the HUD-less input.
inline void OnPresent() {
  if (passthrough::g_presenter_enabled < 0.5f) return;
  const bool after_tonemap = passthrough::g_after_tonemap.exchange(false, std::memory_order_relaxed);
  auto& state = passthrough::g_state;
  const std::unique_lock lock(state.mutex);
  if (state.presenter.swapchain == nullptr) return;
  auto& inputs = state.inputs;
  if (!after_tonemap) {
    state.status.frames_without_tonemap += 1u;
    return;
  }
  if (inputs.copy_pending) {
    CopyPendingInputs();
  }
  bool replayed = false;
  HRESULT hr = E_UNEXPECTED;
  if (inputs.final_seen && inputs.draws_after_final == 0u && inputs.scene_copy != nullptr) {
    ID3D11DeviceContext4* const context = state.context11.Get();
    std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> game_rtvs = {};
    ID3D11DepthStencilView* game_dsv = nullptr;
    context->OMGetRenderTargets(static_cast<UINT>(game_rtvs.size()), game_rtvs.data(), &game_dsv);
    ID3D11ShaderResourceView* game_srv = nullptr;
    context->PSGetShaderResources(0u, 1u, &game_srv);
    hr = ((game_rtvs[0] != nullptr && game_srv != nullptr) ? S_OK : E_UNEXPECTED);
    // The HUD-less texture is the typeless member of the back buffer's group, so its view can use the format of the
    // game's own back-buffer view (an sRGB view encodes on write).
    DXGI_FORMAT hudless_format = DXGI_FORMAT_UNKNOWN;
    switch (state.status.format) {
      case DXGI_FORMAT_B8G8R8A8_UNORM:     hudless_format = DXGI_FORMAT_B8G8R8A8_TYPELESS; break;
      case DXGI_FORMAT_R8G8B8A8_UNORM:     hudless_format = DXGI_FORMAT_R8G8B8A8_TYPELESS; break;
      case DXGI_FORMAT_R10G10B10A2_UNORM:  hudless_format = DXGI_FORMAT_R10G10B10A2_TYPELESS; break;
      case DXGI_FORMAT_R16G16B16A16_FLOAT: hudless_format = DXGI_FORMAT_R16G16B16A16_TYPELESS; break;
      default:                             break;
    }
    if (SUCCEEDED(hr)) {
      hr = EnsureSharedInput(&inputs.hudless, state.status.width, state.status.height, hudless_format,
                             static_cast<UINT>(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE));
    }
    if (SUCCEEDED(hr)) {
      D3D11_RENDER_TARGET_VIEW_DESC game_rtv_desc = {};
      game_rtvs[0]->GetDesc(&game_rtv_desc);
      D3D11_RENDER_TARGET_VIEW_DESC hudless_rtv_desc = {};
      Microsoft::WRL::ComPtr<ID3D11Resource> hudless_rtv_resource;
      if (inputs.hudless_rtv != nullptr) {
        inputs.hudless_rtv->GetDesc(&hudless_rtv_desc);
        inputs.hudless_rtv->GetResource(hudless_rtv_resource.GetAddressOf());
      }
      if (inputs.hudless_rtv == nullptr || hudless_rtv_desc.Format != game_rtv_desc.Format
          || hudless_rtv_resource.Get() != static_cast<ID3D11Resource*>(inputs.hudless.texture.Get())) {
        hr = state.device11->CreateRenderTargetView(inputs.hudless.texture.Get(), &game_rtv_desc,
                                                    inputs.hudless_rtv.ReleaseAndGetAddressOf());
      }
    }
    if (SUCCEEDED(hr)) {
      D3D11_SHADER_RESOURCE_VIEW_DESC game_srv_desc = {};
      game_srv->GetDesc(&game_srv_desc);
      D3D11_SHADER_RESOURCE_VIEW_DESC scene_srv_desc = {};
      Microsoft::WRL::ComPtr<ID3D11Resource> scene_srv_resource;
      if (inputs.scene_copy_srv != nullptr) {
        inputs.scene_copy_srv->GetDesc(&scene_srv_desc);
        inputs.scene_copy_srv->GetResource(scene_srv_resource.GetAddressOf());
      }
      if (inputs.scene_copy_srv == nullptr || scene_srv_desc.Format != game_srv_desc.Format
          || scene_srv_resource.Get() != static_cast<ID3D11Resource*>(inputs.scene_copy.Get())) {
        hr = state.device11->CreateShaderResourceView(inputs.scene_copy.Get(), &game_srv_desc,
                                                      inputs.scene_copy_srv.ReleaseAndGetAddressOf());
      }
    }
    if (SUCCEEDED(hr)) {
      context->Wait(state.consumed_fence11.Get(), state.presenter.frame_fence_value);
      ID3D11RenderTargetView* const hudless_rtv = inputs.hudless_rtv.Get();
      ID3D11ShaderResourceView* const scene_srv = inputs.scene_copy_srv.Get();
      context->OMSetRenderTargets(1u, &hudless_rtv, game_dsv);
      context->PSSetShaderResources(0u, 1u, &scene_srv);
      const passthrough::DrawArgs& args = inputs.final_args;
      if (args.indexed) {
        context->DrawIndexedInstanced(args.count, args.instance_count, args.first, args.vertex_offset, args.first_instance);
      } else {
        context->DrawInstanced(args.count, args.instance_count, args.first, args.first_instance);
      }
      context->OMSetRenderTargets(static_cast<UINT>(game_rtvs.size()), game_rtvs.data(), game_dsv);
      context->PSSetShaderResources(0u, 1u, &game_srv);
      replayed = true;
    }
    for (ID3D11RenderTargetView* game_rtv : game_rtvs) {
      if (game_rtv != nullptr) {
        game_rtv->Release();
      }
    }
    if (game_dsv != nullptr) {
      game_dsv->Release();
    }
    if (game_srv != nullptr) {
      game_srv->Release();
    }
  }
  if (replayed) {
    inputs.replayed_frame = state.status.presented_frames;
    state.status.hudless_replays += 1u;
  } else {
    state.status.frames_without_final_draw += 1u;
    if (inputs.final_seen) {
      state.status.inputs_hr = static_cast<uint32_t>(hr);
      state.status.inputs_failure = "replay final draw";
    }
  }
  if (replayed != inputs.last_replayed) {
    inputs.last_replayed = replayed;
    reshade::log::message(
        reshade::log::level::info,
        std::format("[Falcom Engine+] [framegen] HUD-less replay {} final_draw_seen={} draws_after_final={} indexed={} "
                    "count={} hr=0x{:08x}",
                    (replayed ? "active" : "inactive"), inputs.final_seen, inputs.draws_after_final,
                    inputs.final_args.indexed, inputs.final_args.count, static_cast<uint32_t>(hr))
            .c_str());
  }
  inputs.tonemap_target.Reset();
  inputs.copy_pending = false;
  inputs.final_seen = false;
  inputs.draws_after_final = 0u;
}

}  // namespace falcom_framegen::inputs
