#pragma once

#include <Windows.h>
#include <d3d12.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>

#include <include/reshade.hpp>

#include "../../../utils/log.hpp"
#include "../amd-fsr/framegeneration/include/ffx_framegeneration.h"
#include "../amd-fsr/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"
#include "../options.hpp"
#include "../presentation.hpp"
#include "../upscaling/fsr.hpp"
#include "../upscaling/upscaling.hpp"
#include "./inputs.hpp"

namespace fate_extra::frame_generation::fsrfg {

using namespace reshade::api;

struct State {
  std::shared_mutex mutex;
  ffxContext context = nullptr;
  command_queue* queue = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  bool hdr = false;
  uint64_t frame_id = 0u;
  bool was_enabled = false;
  std::chrono::steady_clock::time_point last_time = {};
  bool logged_context_failure = false;
  bool logged_configure_failure = false;
  bool logged_prepare_failure = false;
};
inline State state;

static ffxReturnCode_t Dispatch(ffxDispatchDescFrameGeneration* params, void* context) {
  const auto result = upscaling::fsr::state.dispatch(static_cast<ffxContext*>(context), &params->header);
  if (result != FFX_API_RETURN_OK) {
    static bool logged_dispatch_failure = false;
    if (!logged_dispatch_failure) {
      logged_dispatch_failure = true;
      renodx::utils::log::e("fate-extra FSR FG: frame generation dispatch failed (", result, ").");
    }
  }
  return result;
}

inline void TeardownContext(command_queue* queue) {
  if (state.context != nullptr) {
    ffxConfigureDescFrameGeneration disable = {};
    disable.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    disable.swapChain = presentation::state.ffx_swapchain;
    disable.frameGenerationEnabled = false;
    upscaling::fsr::state.configure(&state.context, &disable.header);
  }
  if (presentation::state.ffx_swapchain_context != nullptr) {
    ffxDispatchDescFrameGenerationSwapChainWaitForPresentsDX12 wait_for_presents = {
        .header = {.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_WAIT_FOR_PRESENTS_DX12,
                   .pNext = nullptr},
    };
    upscaling::fsr::state.dispatch(&presentation::state.ffx_swapchain_context, &wait_for_presents.header);
  }
  if (queue != nullptr) {
    queue->flush_immediate_command_list();
    queue->wait_idle();
  }
  if (state.context != nullptr) {
    upscaling::fsr::state.destroy(&state.context, nullptr);
    state.context = nullptr;
  }
}

inline void OnPresent(command_queue* queue, swapchain* swapchain, const rect*, const rect*, uint32_t, const rect*) {
  if (presentation::state.ffx_swapchain == nullptr) return;
  if (queue == nullptr || swapchain == nullptr) return;
  const std::unique_lock lock(state.mutex);
  state.queue = queue;

  const uint32_t current_frame = static_cast<uint32_t>(upscaling::frame_index);
  std::optional<upscaling::FrameInputs> frame;
  uint64_t published_frame = UINT64_MAX;
  resource hudless = {};
  resource ui_color_alpha = {};
  uint32_t back_buffer_width = 0u;
  uint32_t back_buffer_height = 0u;
  format back_buffer_format = format::unknown;
  {
    const std::shared_lock frame_generation_lock(frame_generation::state.mutex);
    const std::shared_lock upscaling_lock(upscaling::mutex);
    published_frame = frame_generation::state.published_frame;
    hudless = frame_generation::state.hudless;
    ui_color_alpha = frame_generation::state.ui_color_alpha;
    back_buffer_width = frame_generation::state.width;
    back_buffer_height = frame_generation::state.height;
    back_buffer_format = frame_generation::state.output_format;
    if (upscaling::frame_inputs) frame = *upscaling::frame_inputs;
  }

  const bool usable = frame.has_value()
                      && frame->camera.camera_matrices_valid
                      && frame->camera.projection_valid
                      && frame->camera.camera.valid
                      && published_frame == current_frame
                      && hudless.handle != 0u
                      && ui_color_alpha.handle != 0u
                      && frame->depth.handle != 0u
                      && frame->motion.handle != 0u;
  bool enabled = options::frame_generation == static_cast<float>(options::FrameGeneration::FSR) && usable;
  const auto back_buffer_dxgi_format = static_cast<DXGI_FORMAT>(back_buffer_format);
  const auto color_space = swapchain->get_color_space();
  const bool hdr = color_space == reshade::api::color_space::hdr10_st2084
                || color_space == reshade::api::color_space::extended_srgb_linear;

  if (options::frame_generation == static_cast<float>(options::FrameGeneration::FSR)) {
    const bool key_changed = state.width != back_buffer_width || state.height != back_buffer_height
                             || state.format != back_buffer_dxgi_format || state.hdr != hdr;
    const bool key_valid = back_buffer_width != 0u && back_buffer_height != 0u
                           && back_buffer_format != format::unknown;
    if (key_changed && enabled && key_valid) {
      TeardownContext(queue);
      const uint32_t flags = static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED)
                           | static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_DEPTH_INFINITE)
                           | (hdr ? static_cast<uint32_t>(FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE) : 0u);
      ffxCreateContextDescFrameGenerationVersion version = {
          .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION, .pNext = nullptr},
          .version = FFX_FRAMEGENERATION_VERSION,
      };
      ffxCreateBackendDX12Desc backend = {
          .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12, .pNext = &version.header},
          .device = reinterpret_cast<ID3D12Device*>(queue->get_device()->get_native()),
      };
      ffxCreateContextDescFrameGenerationHudless hudless_format = {
          .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS, .pNext = &backend.header},
          .hudlessBackBufferFormat = ffxApiGetSurfaceFormatDX12(back_buffer_dxgi_format),
      };
      ffxCreateContextDescFrameGeneration description = {
          .header = {.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION, .pNext = &hudless_format.header},
          .flags = flags,
          .displaySize = {.width = back_buffer_width, .height = back_buffer_height},
          .maxRenderSize = {.width = back_buffer_width, .height = back_buffer_height},
          .backBufferFormat = ffxApiGetSurfaceFormatDX12(back_buffer_dxgi_format),
      };
      const auto result = upscaling::fsr::state.create(&state.context, &description.header, nullptr);
      state.width = back_buffer_width;
      state.height = back_buffer_height;
      state.format = back_buffer_dxgi_format;
      state.hdr = hdr;
      if (result != FFX_API_RETURN_OK) {
        state.context = nullptr;
        if (!state.logged_context_failure) {
          state.logged_context_failure = true;
          renodx::utils::log::e(
              "fate-extra FSR FG: ffxCreateContext failed (", result, ") for ",
              back_buffer_width, "x", back_buffer_height, " format=", static_cast<uint32_t>(back_buffer_dxgi_format),
              " hdr=", hdr, ".");
        }
        enabled = false;
      }
    }
  }
  if (state.context == nullptr) return;
  if (state.width != back_buffer_width || state.height != back_buffer_height
      || state.format != back_buffer_dxgi_format || state.hdr != hdr) {
    enabled = false;
  }

  ++state.frame_id;
  const auto now = std::chrono::steady_clock::now();
  float frame_time_delta = 16.6667f;
  if (state.last_time != std::chrono::steady_clock::time_point{}) {
    frame_time_delta = std::clamp(
        std::chrono::duration<float, std::milli>(now - state.last_time).count(), 1.f, 100.f);
  }
  state.last_time = now;

  ffxConfigureDescFrameGeneration configure = {};
  configure.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
  configure.swapChain = presentation::state.ffx_swapchain;
  configure.frameGenerationCallback = &Dispatch;
  configure.frameGenerationCallbackUserContext = &state.context;
  configure.frameGenerationEnabled = enabled;
  configure.allowAsyncWorkloads = false;
  if (enabled) {
    configure.HUDLessColor = ffxApiGetResourceDX12(
        reinterpret_cast<ID3D12Resource*>(hudless.handle), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    configure.HUDLessColor.description.format = ffxApiGetSurfaceFormatDX12(back_buffer_dxgi_format);
  }
  configure.generationRect = {
      .left = 0,
      .top = 0,
      .width = static_cast<int32_t>(state.width),
      .height = static_cast<int32_t>(state.height),
  };
  configure.frameID = state.frame_id;
  auto result = upscaling::fsr::state.configure(&state.context, &configure.header);
  if (result != FFX_API_RETURN_OK) {
    if (!state.logged_configure_failure) {
      state.logged_configure_failure = true;
      renodx::utils::log::e("fate-extra FSR FG: configure failed (", result, ").");
    }
  }

  if (enabled) {
    command_list* commands = queue->get_immediate_command_list();
    if (commands != nullptr) {
      ffxDispatchDescFrameGenerationPrepareV2 prepare = {};
      prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
      prepare.frameID = state.frame_id;
      prepare.commandList = reinterpret_cast<ID3D12GraphicsCommandList*>(commands->get_native());
      prepare.renderSize = {.width = frame->render_width, .height = frame->render_height};
      prepare.jitterOffset = {.x = frame->jitter_x, .y = frame->jitter_y};
      prepare.motionVectorScale = {.x = 1.f, .y = 1.f};
      prepare.frameTimeDelta = frame_time_delta;
      prepare.reset = frame->camera_cut || !state.was_enabled;
      prepare.cameraNear = frame->camera_near;
      prepare.cameraFar = FLT_MAX;
      prepare.cameraFovAngleVertical = frame->camera_fov_vertical;
      prepare.viewSpaceToMetersFactor = 0.01f;
      prepare.depth = ffxApiGetResourceDX12(
          reinterpret_cast<ID3D12Resource*>(frame->depth.handle), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
      prepare.motionVectors = ffxApiGetResourceDX12(
          reinterpret_cast<ID3D12Resource*>(frame->motion.handle), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
      const auto& camera = frame->camera.camera;
      std::copy(camera.position.begin(), camera.position.end(), prepare.cameraPosition);
      std::copy(camera.up.begin(), camera.up.end(), prepare.cameraUp);
      std::copy(camera.right.begin(), camera.right.end(), prepare.cameraRight);
      std::copy(camera.forward.begin(), camera.forward.end(), prepare.cameraForward);
      result = upscaling::fsr::state.dispatch(&state.context, &prepare.header);
      if (result != FFX_API_RETURN_OK) {
        if (!state.logged_prepare_failure) {
          state.logged_prepare_failure = true;
          renodx::utils::log::e("fate-extra FSR FG: frame generation prepare failed (", result, ").");
        }
      }
      queue->flush_immediate_command_list();
    }
  }

  state.was_enabled = enabled;
}

inline void OnDestroySwapchain(swapchain* swapchain, bool resize) {
  if (resize) return;
  if (presentation::state.ffx_swapchain == nullptr) return;
  if (swapchain == nullptr
      || swapchain->get_native() != reinterpret_cast<uint64_t>(presentation::state.ffx_swapchain)) {
    return;
  }
  const std::unique_lock lock(state.mutex);
  TeardownContext(state.queue);
  if (presentation::state.ffx_swapchain_context != nullptr) {
    upscaling::fsr::state.destroy(&presentation::state.ffx_swapchain_context, nullptr);
  }
  presentation::state.ffx_swapchain_context = nullptr;
  presentation::state.ffx_swapchain = nullptr;
  state.width = 0u;
  state.height = 0u;
  state.format = DXGI_FORMAT_UNKNOWN;
  state.hdr = false;
  state.frame_id = 0u;
  state.was_enabled = false;
  state.last_time = {};
  state.queue = nullptr;
}

inline void OnDestroyDevice(device* dev) {
  const std::unique_lock lock(state.mutex);
  if (dev != presentation::state.device) return;
  TeardownContext(nullptr);
  state.width = 0u;
  state.height = 0u;
  state.format = DXGI_FORMAT_UNKNOWN;
  state.hdr = false;
  state.frame_id = 0u;
  state.was_enabled = false;
  state.last_time = {};
  state.queue = nullptr;
}

}  // namespace fate_extra::frame_generation::fsrfg
