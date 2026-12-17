#pragma once

// Frame generation M3: the inputs frame generation needs from the D3D11 frame, copied into textures shared with the
// presenter device. The HUD-less image replays the game's final composite draw on the scene as it was before the UI,
// with the final pass's own shader and constants (the companion's in HDR) still bound, so it is encoded exactly like the
// back buffer. Depth and motion are the internal-resolution GBuffer inputs. Runs only while the presenter is engaged.

#include <include/reshade.hpp>

#include <Windows.h>
#include <d3d11_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <format>
#include <shared_mutex>

#include "../../../utils/state.hpp"
#include "./framegen_passthrough.hpp"
#include <embed/framegen_depth_convert.h>

namespace falcom_framegen::inputs {

// The game's HUD pixel shaders (addon.cpp sets them per game at attach; unused entries stay 0). When the final pass reads a
// target other than the tonemap target (Kai), that target is copied before the first of them draws into it.
inline std::array<uint32_t, 3> g_hud_pixel_shaders = {};

// Copies the final pass's t0 as it is now, for the HUD-less replay: before the frame's first HUD draw into it, or at the
// final draw when no HUD draw went into it. Caller holds g_state.mutex.
inline void CopyHudlessSource(uint64_t source) {
  auto& state = passthrough::g_state;
  auto& inputs = state.inputs;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> scene;
  if (FAILED(reinterpret_cast<ID3D11Resource*>(source)->QueryInterface(IID_PPV_ARGS(scene.GetAddressOf())))) {  // NOLINT(performance-no-int-to-ptr)
    return;
  }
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
      state.status.inputs_hr = static_cast<uint32_t>(hr);
      state.status.inputs_failure = "create scene copy";
      return;
    }
  }
  passthrough::MarkGpuSpan(&state, passthrough::GpuSpan::HUDLESS, false);
  state.context11->CopyResource(inputs.scene_copy.Get(), scene.Get());
  passthrough::MarkGpuSpan(&state, passthrough::GpuSpan::HUDLESS, true);
  inputs.scene_copied = true;
  inputs.scene_copy_source = source;
}

// This frame's HUD-less texture (typeless member of the back buffer's group) and its RTV in the final draw's view format.
// Caller holds g_state.mutex and has acquired the frame slot.
inline HRESULT EnsureHudlessTarget() {
  auto& state = passthrough::g_state;
  auto& inputs = state.inputs;
  // The HUD-less texture is the typeless member of the back buffer's group, so its view can use the format of the game's
  // own back-buffer view (an sRGB view encodes on write).
  DXGI_FORMAT hudless_format = DXGI_FORMAT_UNKNOWN;
  switch (state.status.format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:     hudless_format = DXGI_FORMAT_B8G8R8A8_TYPELESS; break;
    case DXGI_FORMAT_R8G8B8A8_UNORM:     hudless_format = DXGI_FORMAT_R8G8B8A8_TYPELESS; break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:  hudless_format = DXGI_FORMAT_R10G10B10A2_TYPELESS; break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: hudless_format = DXGI_FORMAT_R16G16B16A16_TYPELESS; break;
    default:                             break;
  }
  HRESULT hr = passthrough::EnsureSharedInput(&inputs.hudless, state.status.width, state.status.height, hudless_format,
                                              static_cast<UINT>(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE));
  if (SUCCEEDED(hr)) {
    D3D11_RENDER_TARGET_VIEW_DESC hudless_rtv_desc = {};
    Microsoft::WRL::ComPtr<ID3D11Resource> hudless_rtv_resource;
    if (inputs.hudless_rtv != nullptr) {
      inputs.hudless_rtv->GetDesc(&hudless_rtv_desc);
      inputs.hudless_rtv->GetResource(hudless_rtv_resource.GetAddressOf());
    }
    if (inputs.hudless_rtv == nullptr || hudless_rtv_desc.Format != inputs.final_rtv_desc.Format
        || hudless_rtv_resource.Get() != static_cast<ID3D11Resource*>(inputs.hudless.texture.Get())) {
      hr = state.device11->CreateRenderTargetView(inputs.hudless.texture.Get(), &inputs.final_rtv_desc,
                                                  inputs.hudless_rtv.ReleaseAndGetAddressOf());
    }
  }
  return hr;
}

// M16 Direct: replays the final pass recorded at the previous frame's final draw on source (its t0, still without UI) into
// this frame's HUD-less texture, with the game's pipeline state saved and restored around it. M17: the pass is replayed
// with that frame's buffer contents, copied at its present. Returns false when it cannot (no recorded state, view creation
// failure); the caller then copies the scene (M10 path). Caller holds g_state.mutex.
inline bool ReplayHudlessDirect(uint64_t source) {
  auto& state = passthrough::g_state;
  auto& inputs = state.inputs;
  if (!inputs.final_pipeline_valid || inputs.final_pipeline.pixel_shader == nullptr) return false;
  passthrough::AcquireFrameSlot(&state);
  HRESULT hr = EnsureHudlessTarget();
  if (SUCCEEDED(hr)) {
    hr = passthrough::EnsureShaderResourceView11(state.device11.Get(), reinterpret_cast<ID3D11Resource*>(source),  // NOLINT(performance-no-int-to-ptr)
                                                inputs.final_srv_desc.Format, &inputs.source_srv);
  }
  if (FAILED(hr)) {
    state.status.inputs_hr = static_cast<uint32_t>(hr);
    state.status.inputs_failure = "direct HUD-less views";
    return false;
  }
  ID3D11DeviceContext* const context = state.context11.Get();
  passthrough::PipelineState11 game_state;
  passthrough::CapturePipelineState11(context, true, &game_state);
  passthrough::ApplyPipelineState11(context, inputs.final_pipeline);
  ID3D11RenderTargetView* const hudless_rtv = inputs.hudless_rtv.Get();
  ID3D11ShaderResourceView* const source_srv = inputs.source_srv.Get();
  context->OMSetRenderTargets(1u, &hudless_rtv, nullptr);
  context->PSSetShaderResources(0u, 1u, &source_srv);
  context->RSSetViewports(1u, &inputs.final_viewport);
  const passthrough::DrawArgs& args = inputs.final_args;
  passthrough::MarkGpuSpan(&state, passthrough::GpuSpan::HUDLESS, false);
  if (args.indexed) {
    context->DrawIndexedInstanced(args.count, args.instance_count, args.first, args.vertex_offset, args.first_instance);
  } else {
    context->DrawInstanced(args.count, args.instance_count, args.first, args.first_instance);
  }
  passthrough::MarkGpuSpan(&state, passthrough::GpuSpan::HUDLESS, true);
  // The game's RTV0 can alias source: unbind the SRV first so restoring it is not an RTV/SRV hazard.
  ID3D11ShaderResourceView* const unbind_srv = nullptr;
  context->PSSetShaderResources(0u, 1u, &unbind_srv);
  passthrough::ApplyPipelineState11(context, game_state);
  inputs.scene_copied = true;
  inputs.scene_copy_source = source;
  inputs.direct_replayed = true;
  state.status.hudless_direct_replays += 1u;
  return true;
}

// Copies this frame's depth and motion. Runs at the first draw after the tonemap, when both are final, or at present when no draw followed. Caller holds g_state.mutex.
inline void CopyPendingInputs() {
  auto& state = passthrough::g_state;
  auto& inputs = state.inputs;
  inputs.copy_pending = false;
  ID3D11DeviceContext4* const context = state.context11.Get();
  passthrough::AcquireFrameSlot(&state);
  passthrough::MarkGpuSpan(&state, passthrough::GpuSpan::INPUTS, false);
  const auto record_failure = [&state](const char* what, HRESULT hr) {
    state.status.inputs_hr = static_cast<uint32_t>(hr);
    state.status.inputs_failure = what;
  };
  const auto copy_input = [&](const Microsoft::WRL::ComPtr<ID3D11Resource>& source, passthrough::SharedInput* input,
                              const char* what) {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> source_texture;
    if (source == nullptr || FAILED(source.As(&source_texture))) return false;
    D3D11_TEXTURE2D_DESC source_desc = {};
    source_texture->GetDesc(&source_desc);
    const HRESULT hr = passthrough::EnsureSharedInput(input, source_desc.Width, source_desc.Height, source_desc.Format,
                                                      D3D11_BIND_SHADER_RESOURCE);
    if (FAILED(hr)) {
      record_failure(what, hr);
      return false;
    }
    // Whole subresource 0 at (0, 0): the only copy D3D11 allows from a depth-stencil resource.
    context->CopySubresourceRegion(input->texture.Get(), 0u, 0u, 0u, 0u, source_texture.Get(), 0u, nullptr);
    return true;
  };
  // Depth-stencil formats (D24S8, D32S8) cannot be shared with D3D12, so the depth is converted to R32_FLOAT by a
  // compute pass reading the game's own depth view. Compute state is saved and restored around it.
  bool depth_copied = false;
  if (inputs.pending_depth_srv != nullptr) {
    Microsoft::WRL::ComPtr<ID3D11Resource> depth_resource;
    inputs.pending_depth_srv->GetResource(depth_resource.GetAddressOf());
    Microsoft::WRL::ComPtr<ID3D11Texture2D> depth_texture;
    HRESULT hr = depth_resource.As(&depth_texture);
    D3D11_TEXTURE2D_DESC depth_desc = {};
    if (SUCCEEDED(hr)) {
      depth_texture->GetDesc(&depth_desc);
      hr = passthrough::EnsureSharedInput(&inputs.depth, depth_desc.Width, depth_desc.Height, DXGI_FORMAT_R32_FLOAT,
                                          static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS));
    }
    if (SUCCEEDED(hr)) {
      hr = passthrough::EnsureUnorderedAccessView11(state.device11.Get(), inputs.depth.texture.Get(), &inputs.depth_uav);
    }
    if (SUCCEEDED(hr) && inputs.depth_convert_cs == nullptr) {
      hr = state.device11->CreateComputeShader(__framegen_depth_convert.data(), __framegen_depth_convert.size(), nullptr,
                                               inputs.depth_convert_cs.ReleaseAndGetAddressOf());
    }
    if (SUCCEEDED(hr)) {
      passthrough::DispatchCompute11(context, inputs.depth_convert_cs.Get(),
                                     {inputs.pending_depth_srv.Get(), nullptr}, inputs.depth_uav.Get(),
                                     (depth_desc.Width + 7u) / 8u, (depth_desc.Height + 7u) / 8u);
      depth_copied = true;
      state.status.depth_source_format = depth_desc.Format;
    } else {
      record_failure("convert depth", hr);
    }
  }
  const bool motion_copied = copy_input(inputs.pending_motion, &inputs.motion, "share motion");
  inputs.pending_depth_srv.Reset();
  inputs.pending_motion.Reset();
  passthrough::MarkGpuSpan(&state, passthrough::GpuSpan::INPUTS, true);
  // Only a complete copy counts: frame generation needs both depth and motion.
  if (depth_copied && motion_copied) {
    inputs.copied_frame = state.status.presented_frames;
  }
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
  if (!passthrough::InputsRequested()) return;
  reshade::api::device* const device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  // The copies use the immediate context; a tonemap recorded on a deferred context is not handled.
  auto* const native_context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (native_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  renodx::utils::state::CommandListStateCache state_cache;
  ID3D11RenderTargetView* target_view = nullptr;
  native_context->OMGetRenderTargets(1u, &target_view, nullptr);
  if (target_view == nullptr) return;
  ID3D11Resource* target_resource = nullptr;
  target_view->GetResource(&target_resource);
  target_view->Release();
  if (target_resource == nullptr) return;
  const reshade::api::resource target = {reinterpret_cast<uintptr_t>(target_resource)};
  target_resource->Release();
  const uint32_t tonemap_hash =
      renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader, &state_cache);
  auto& state = passthrough::g_state;
  const std::unique_lock lock(state.mutex);
  if (state.presenter.swapchain == nullptr) return;
  auto& inputs = state.inputs;
  inputs.tonemap_target = reinterpret_cast<ID3D11Resource*>(target.handle);  // NOLINT(performance-no-int-to-ptr)
  inputs.tonemap_hash = tonemap_hash;
  // Re-arm depth and motion on every hook call so the last call of the frame wins (Kai runs its overlay pass twice in
  // some frames; locking on the first call caused character ghosting in both FSR and DLSS FG).
  inputs.pending_depth_srv = reinterpret_cast<ID3D11ShaderResourceView*>(depth_view.handle);  // NOLINT(performance-no-int-to-ptr)
  inputs.pending_motion = reinterpret_cast<ID3D11Resource*>(motion.handle);  // NOLINT(performance-no-int-to-ptr)
  inputs.copy_pending = true;
  inputs.final_seen = false;
  inputs.scene_copied = false;
  inputs.direct_replayed = false;
  inputs.direct_mismatch = false;
  inputs.draws_after_final = 0u;
  passthrough::g_after_tonemap.store(true, std::memory_order_relaxed);
}

// Every draw after the tonemap: runs the pending copies, and records the final composite draw (it writes the back
// buffer and reads the tonemap target at t0) so present can replay it. A draw after it cancels the replay.
inline void RecordDrawAfterTonemap(reshade::api::command_list* cmd_list, const passthrough::DrawArgs& args) {
  if (!passthrough::InputsRequested() || !passthrough::g_after_tonemap.load(std::memory_order_relaxed)) return;
  reshade::api::device* const device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  auto* const native_context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());  // NOLINT(performance-no-int-to-ptr)
  if (native_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  renodx::utils::state::CommandListStateCache state_cache;
  const uint32_t pixel_hash =
      renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader, &state_cache);
  uint64_t target = 0u;
  ID3D11RenderTargetView* target_view = nullptr;
  native_context->OMGetRenderTargets(1u, &target_view, nullptr);
  if (target_view != nullptr) {
    ID3D11Resource* target_resource = nullptr;
    target_view->GetResource(&target_resource);
    target_view->Release();
    if (target_resource != nullptr) {
      target = reinterpret_cast<uint64_t>(target_resource);
      target_resource->Release();
    }
  }
  uint64_t source = 0u;
  ID3D11ShaderResourceView* source_view = nullptr;
  native_context->PSGetShaderResources(0u, 1u, &source_view);
  if (source_view != nullptr) {
    ID3D11Resource* source_resource = nullptr;
    source_view->GetResource(&source_resource);
    source_view->Release();
    if (source_resource != nullptr) {
      source = reinterpret_cast<uint64_t>(source_resource);
      source_resource->Release();
    }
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
  // The HUD-less source is copied before the first draw into it that adds UI: any draw when it is the tonemap target
  // (Sora: unchanged since the tonemap until the HUD), a HUD draw otherwise (Kai: the scene is first composed into it).
  if (passthrough::HudlessRequested() && !inputs.scene_copied && target != 0u && target == inputs.hudless_source
      && (target == tonemap_target
          || (pixel_hash != 0u && std::ranges::find(g_hud_pixel_shaders, pixel_hash) != g_hud_pixel_shaders.end()))) {
    const bool replayed_direct = passthrough::g_hudless_direct >= 0.5f && ReplayHudlessDirect(target);
    if (!replayed_direct) {
      CopyHudlessSource(target);
    }
  }
  // The final composite: the frame's last draw into the back buffer that reads a t0.
  const bool final_candidate = target != 0u && target == reinterpret_cast<uint64_t>(state.back_buffer11) && source != 0u;
  if (final_candidate) {
    // No UI went into the source this frame: it is copied as it is. A source that changed is learned for the next frame.
    if (passthrough::HudlessRequested() && !inputs.scene_copied && source == inputs.hudless_source) {
      CopyHudlessSource(source);
    }
    inputs.hudless_source = source;
    inputs.final_source = source;
    inputs.final_seen = true;
    inputs.final_args = args;
    inputs.draws_after_final = 0u;
    // The final draw's render target, t0 and viewport, recorded now: the game may unbind them before present.
    ID3D11RenderTargetView* final_rtv = nullptr;
    native_context->OMGetRenderTargets(1u, &final_rtv, nullptr);
    ID3D11ShaderResourceView* final_srv = nullptr;
    native_context->PSGetShaderResources(0u, 1u, &final_srv);
    UINT viewport_count = 1u;
    D3D11_VIEWPORT final_viewport = {};
    native_context->RSGetViewports(&viewport_count, &final_viewport);
    inputs.final_views_valid = final_rtv != nullptr && final_srv != nullptr && viewport_count >= 1u;
    if (final_rtv != nullptr) {
      final_rtv->GetDesc(&inputs.final_rtv_desc);
      final_rtv->Release();
    }
    if (final_srv != nullptr) {
      final_srv->GetDesc(&inputs.final_srv_desc);
      final_srv->Release();
    }
    inputs.final_viewport = final_viewport;
    if (passthrough::g_hudless_direct >= 0.5f) {
      // A frame whose HUD-less image was replayed with other shaders than its own final draw's is not used.
      ID3D11PixelShader* final_pixel_shader = nullptr;
      native_context->PSGetShader(&final_pixel_shader, nullptr, nullptr);
      ID3D11VertexShader* final_vertex_shader = nullptr;
      native_context->VSGetShader(&final_vertex_shader, nullptr, nullptr);
      inputs.direct_mismatch = inputs.direct_replayed
                               && (final_pixel_shader != inputs.final_pipeline.pixel_shader.Get()
                                   || final_vertex_shader != inputs.final_pipeline.vertex_shader.Get());
      if (final_pixel_shader != nullptr) {
        final_pixel_shader->Release();
      }
      if (final_vertex_shader != nullptr) {
        final_vertex_shader->Release();
      }
      passthrough::CapturePipelineState11(native_context, false, &inputs.final_pipeline);
      inputs.final_pipeline_valid = inputs.final_views_valid;
    } else {
      inputs.final_pipeline_valid = false;
    }
  } else if (inputs.final_seen) {
    inputs.draws_after_final += 1u;
  }
  // The trace is a ring of the frame's last TRACE_DRAW_LIMIT post-tonemap draws, so the final draw and anything drawn
  // after it are always in it.
  if (passthrough::g_framegen_debug >= 0.5f) {
    const passthrough::TraceDraw draw = {.ordinal = inputs.draws_after_tonemap,
                                         .pixel_hash = pixel_hash,
                                         .target = target,
                                         .source = source,
                                         .final_candidate = final_candidate};
    inputs.trace[inputs.draws_after_tonemap % inputs.trace.size()] = draw;
    inputs.trace_count = std::min<uint32_t>(inputs.trace_count + 1u, static_cast<uint32_t>(inputs.trace.size()));
    if (inputs.draws_after_tonemap < inputs.head_trace.size()) {
      inputs.head_trace[inputs.draws_after_tonemap] = draw;
    }
  }
  inputs.draws_after_tonemap += 1u;
}

inline bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
                   uint32_t first_instance) {
  passthrough::StampFirstGameDraw(cmd_list);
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
  passthrough::StampFirstGameDraw(cmd_list);
  RecordDrawAfterTonemap(cmd_list, {.indexed = true,
                                    .count = index_count,
                                    .instance_count = instance_count,
                                    .first = first_index,
                                    .vertex_offset = vertex_offset,
                                    .first_instance = first_instance});
  return false;
}

// The present event (before ReShade renders its effects, before reshade_present). The final draw's shader, constants,
// samplers and geometry are still bound; its render target, t0 and viewport may already be unbound, so the descriptions
// recorded at the draw are used. Only RTV0, PS t0 and the viewport are swapped for the replay, then restored to whatever
// is bound now; the replay writes the HUD-less input.
inline void OnPresent() {
  if (!passthrough::InputsRequested()) return;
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
  const char* replay_failure = nullptr;
  if (!passthrough::HudlessRequested()) {
    replay_failure = "HUD-less input off";
  } else if (!inputs.final_seen) {
    replay_failure = "no final draw this frame";
  } else if (inputs.draws_after_final != 0u) {
    replay_failure = "draws after the final draw";
  } else if (inputs.direct_mismatch) {
    replay_failure = "final pass changed since the direct replay";
  } else if (!inputs.scene_copied || inputs.scene_copy_source != inputs.final_source) {
    replay_failure = "no HUD-less source copy";
  } else if (!inputs.final_views_valid) {
    replay_failure = "final draw had no render target or t0";
  }
  ID3D11DeviceContext4* const context = state.context11.Get();
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> game_rtvs = {};
  ID3D11DepthStencilView* game_dsv = nullptr;
  ID3D11ShaderResourceView* game_srv = nullptr;
  ID3D11PixelShader* game_ps = nullptr;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> game_viewports = {};
  auto game_viewport_count = static_cast<UINT>(game_viewports.size());
  context->OMGetRenderTargets(static_cast<UINT>(game_rtvs.size()), game_rtvs.data(), &game_dsv);
  context->PSGetShaderResources(0u, 1u, &game_srv);
  context->PSGetShader(&game_ps, nullptr, nullptr);
  context->RSGetViewports(&game_viewport_count, game_viewports.data());
  inputs.last_present_rtv_bound = game_rtvs[0] != nullptr;
  inputs.last_present_srv_bound = game_srv != nullptr;
  inputs.last_present_ps_bound = game_ps != nullptr;
  if (replay_failure == nullptr && !inputs.direct_replayed && game_ps == nullptr) {
    replay_failure = "pixel shader unbound at present";
  }
  HRESULT hr = S_OK;
  bool replayed = false;
  if (replay_failure == nullptr && inputs.direct_replayed) {
    replayed = true;  // M16 Direct: replayed before the HUD; nothing left to draw at present
  } else if (replay_failure == nullptr) {
    passthrough::AcquireFrameSlot(&state);
    hr = EnsureHudlessTarget();
    if (SUCCEEDED(hr)) {
      D3D11_SHADER_RESOURCE_VIEW_DESC scene_srv_desc = {};
      Microsoft::WRL::ComPtr<ID3D11Resource> scene_srv_resource;
      if (inputs.scene_copy_srv != nullptr) {
        inputs.scene_copy_srv->GetDesc(&scene_srv_desc);
        inputs.scene_copy_srv->GetResource(scene_srv_resource.GetAddressOf());
      }
      if (inputs.scene_copy_srv == nullptr || scene_srv_desc.Format != inputs.final_srv_desc.Format
          || scene_srv_resource.Get() != static_cast<ID3D11Resource*>(inputs.scene_copy.Get())) {
        hr = state.device11->CreateShaderResourceView(inputs.scene_copy.Get(), &inputs.final_srv_desc,
                                                      inputs.scene_copy_srv.ReleaseAndGetAddressOf());
      }
    }
    if (SUCCEEDED(hr)) {
      ID3D11RenderTargetView* const hudless_rtv = inputs.hudless_rtv.Get();
      ID3D11ShaderResourceView* const scene_srv = inputs.scene_copy_srv.Get();
      context->OMSetRenderTargets(1u, &hudless_rtv, game_dsv);
      context->PSSetShaderResources(0u, 1u, &scene_srv);
      context->RSSetViewports(1u, &inputs.final_viewport);
      const passthrough::DrawArgs& args = inputs.final_args;
      passthrough::MarkGpuSpan(&state, passthrough::GpuSpan::HUDLESS, false);
      if (args.indexed) {
        context->DrawIndexedInstanced(args.count, args.instance_count, args.first, args.vertex_offset, args.first_instance);
      } else {
        context->DrawInstanced(args.count, args.instance_count, args.first, args.first_instance);
      }
      passthrough::MarkGpuSpan(&state, passthrough::GpuSpan::HUDLESS, true);
      context->OMSetRenderTargets(static_cast<UINT>(game_rtvs.size()), game_rtvs.data(), game_dsv);
      context->PSSetShaderResources(0u, 1u, &game_srv);
      context->RSSetViewports(game_viewport_count, game_viewports.data());
      replayed = true;
    } else {
      replay_failure = "create HUD-less view";
    }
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
  if (game_ps != nullptr) {
    game_ps->Release();
  }
  // M17 Direct: the final pass's buffers still hold what its draw read (ReShade rewrites RenoDX's b13 on every push, so
  // by the next frame's HUD they hold other values). Their contents are copied now, when the final draw was the frame's
  // last, and the recorded state points at the copies: the next direct replay reads this frame's values and no game
  // buffer stays referenced across frames. Otherwise the next frame copies the scene (M10 path).
  if (inputs.final_pipeline_valid && inputs.final_seen && inputs.draws_after_final == 0u) {
    HRESULT snapshot_hr = S_OK;
    uint32_t snapshot_buffers = 0u;
    uint64_t snapshot_bytes = 0u;
    const auto snapshot_buffer = [&](Microsoft::WRL::ComPtr<ID3D11Buffer>* bound,
                                     Microsoft::WRL::ComPtr<ID3D11Buffer>* snapshot) {
      if (*bound == nullptr || FAILED(snapshot_hr)) return;
      D3D11_BUFFER_DESC source_desc = {};
      (*bound)->GetDesc(&source_desc);
      // CopyResource needs the same type and size; usage and CPU access may differ (a DYNAMIC or IMMUTABLE source
      // copies into a DEFAULT buffer). Only buffer-layout misc flags are kept (never SHARED or GDI flags).
      constexpr UINT LAYOUT_MISC_FLAGS = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS
                                         | D3D11_RESOURCE_MISC_BUFFER_STRUCTURED | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
      const D3D11_BUFFER_DESC snapshot_desc = {
          .ByteWidth = source_desc.ByteWidth,
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = source_desc.BindFlags,
          .CPUAccessFlags = 0u,
          .MiscFlags = source_desc.MiscFlags & LAYOUT_MISC_FLAGS,
          .StructureByteStride = ((source_desc.MiscFlags & D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) != 0u
                                      ? source_desc.StructureByteStride
                                      : 0u),
      };
      D3D11_BUFFER_DESC existing_desc = {};
      if (*snapshot != nullptr) {
        (*snapshot)->GetDesc(&existing_desc);
      }
      if (*snapshot == nullptr || existing_desc.ByteWidth != snapshot_desc.ByteWidth
          || existing_desc.BindFlags != snapshot_desc.BindFlags || existing_desc.MiscFlags != snapshot_desc.MiscFlags
          || existing_desc.StructureByteStride != snapshot_desc.StructureByteStride) {
        snapshot_hr = state.device11->CreateBuffer(&snapshot_desc, nullptr, snapshot->ReleaseAndGetAddressOf());
        if (FAILED(snapshot_hr)) return;
      }
      context->CopyResource(snapshot->Get(), bound->Get());
      *bound = *snapshot;
      snapshot_buffers += 1u;
      snapshot_bytes += source_desc.ByteWidth;
    };
    passthrough::PipelineState11& pipeline = inputs.final_pipeline;
    for (uint32_t slot = 0u; slot < passthrough::PIPELINE_CB_SLOTS; ++slot) {
      snapshot_buffer(&pipeline.vs_constant_buffers[slot], &inputs.vs_cb_snapshots[slot]);
      snapshot_buffer(&pipeline.ps_constant_buffers[slot], &inputs.ps_cb_snapshots[slot]);
    }
    for (uint32_t slot = 0u; slot < passthrough::PIPELINE_VB_SLOTS; ++slot) {
      snapshot_buffer(&pipeline.vertex_buffers[slot], &inputs.vb_snapshots[slot]);
    }
    if (inputs.final_args.indexed) {
      snapshot_buffer(&pipeline.index_buffer, &inputs.ib_snapshot);
    } else {
      pipeline.index_buffer.Reset();  // a non-indexed final draw reads none; no game buffer is kept
    }
    if (SUCCEEDED(snapshot_hr)) {
      state.status.hudless_snapshot_buffers = snapshot_buffers;
      state.status.hudless_snapshot_bytes = snapshot_bytes;
    } else {
      inputs.final_pipeline_valid = false;
      state.status.inputs_hr = static_cast<uint32_t>(snapshot_hr);
      state.status.inputs_failure = "direct buffer snapshot";
    }
  } else {
    inputs.final_pipeline_valid = false;
  }
  // The trace ring in draw order.
  const auto copy_trace = [&inputs](std::array<passthrough::TraceDraw, passthrough::TRACE_DRAW_LIMIT>* destination) {
    const uint32_t first = inputs.draws_after_tonemap - inputs.trace_count;
    for (uint32_t index = 0u; index < inputs.trace_count; ++index) {
      (*destination)[index] = inputs.trace[(first + index) % inputs.trace.size()];
    }
  };
  copy_trace(&inputs.last_trace);
  inputs.last_head_trace = inputs.head_trace;
  inputs.last_head_count = std::min<uint32_t>(inputs.draws_after_tonemap, static_cast<uint32_t>(inputs.head_trace.size()));
  inputs.last_trace_count = inputs.trace_count;
  inputs.last_draws_after_tonemap = inputs.draws_after_tonemap;
  inputs.last_tonemap_target = reinterpret_cast<uint64_t>(inputs.tonemap_target.Get());
  inputs.last_back_buffer = reinterpret_cast<uint64_t>(state.back_buffer11);
  inputs.last_final_seen = inputs.final_seen;
  inputs.last_draws_after_final = inputs.draws_after_final;
  inputs.last_final_args = inputs.final_args;
  inputs.last_final_rtv_format = inputs.final_rtv_desc.Format;
  inputs.last_final_srv_format = inputs.final_srv_desc.Format;
  inputs.last_final_viewport = inputs.final_viewport;
  if (replayed) {
    inputs.replayed_frame = state.status.presented_frames;
    state.status.hudless_replays += 1u;
    state.status.replay_detail = (inputs.direct_replayed ? "ok (direct)" : "ok");
  } else {
    state.status.replay_detail = std::format("{} (hr=0x{:08x})", replay_failure, static_cast<uint32_t>(hr));
    if (passthrough::HudlessRequested()) {
      state.status.frames_without_final_draw += 1u;
      // Kept apart from inputs_failure (copy/share errors): a replay failure belongs to its frame and is shown as the last
      // one, with that frame's trace kept for the report.
      state.status.last_replay_failure = std::format("{} at frame {}", replay_failure, state.status.presented_frames);
      auto& failure = state.replay_failure;
      copy_trace(&failure.trace);
      failure.trace_count = inputs.trace_count;
      failure.draws_after_tonemap = inputs.draws_after_tonemap;
      failure.draws_after_final = inputs.draws_after_final;
      failure.frame = state.status.presented_frames;
      failure.tonemap_target = reinterpret_cast<uint64_t>(inputs.tonemap_target.Get());
      failure.back_buffer = reinterpret_cast<uint64_t>(state.back_buffer11);
      failure.reason = replay_failure;
    }
  }
  if (state.status.replay_detail != inputs.logged_replay_detail) {
    inputs.logged_replay_detail = state.status.replay_detail;
    passthrough::NoteLog(std::format("HUD-less replay {} final_draw_seen={} draws_after_final={} indexed={} count={} "
                                     "present_bound rtv={} srv={} ps={}",
                                     state.status.replay_detail, inputs.final_seen, inputs.draws_after_final,
                                     inputs.final_args.indexed, inputs.final_args.count, inputs.last_present_rtv_bound,
                                     inputs.last_present_srv_bound, inputs.last_present_ps_bound));
  }
  if (passthrough::g_framegen_debug >= 0.5f && state.status.presented_frames % 300u == 0u) {
    passthrough::NoteLog(std::format("summary presented={} replays={} without_final={} without_tonemap={} draws_after_tonemap={} "
                                     "dlssg={} fsrfg={}",
                                     state.status.presented_frames, state.status.hudless_replays,
                                     state.status.frames_without_final_draw, state.status.frames_without_tonemap,
                                     inputs.draws_after_tonemap, passthrough::DlssgReasonName(state.status.dlssg_reason),
                                     passthrough::FsrfgReasonName(state.status.fsrfg_reason)));
  }
  inputs.tonemap_target.Reset();
  inputs.copy_pending = false;
  inputs.scene_copied = false;
  inputs.direct_replayed = false;
  inputs.direct_mismatch = false;
  inputs.final_seen = false;
  inputs.draws_after_final = 0u;
  inputs.final_views_valid = false;
  inputs.trace_count = 0u;
  inputs.draws_after_tonemap = 0u;
}

}  // namespace falcom_framegen::inputs
