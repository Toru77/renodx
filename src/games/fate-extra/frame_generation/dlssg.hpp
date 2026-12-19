#pragma once

#include <d3d12.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <span>

#include <include/reshade.hpp>

#include <sl_dlss_g.h>
#include <sl_pcl.h>
#include <sl_reflex.h>

#include "../../../utils/dlss/owned_streamline.hpp"
#include "../../../utils/log.hpp"
#include "../../../utils/settings.hpp"
#include "../options.hpp"
#include "../streamline.hpp"
#include "../upscaling/upscaling.hpp"
#include "./inputs.hpp"

namespace fate_extra::frame_generation::dlssg {

using namespace reshade::api;

struct State {
  std::shared_mutex mutex;
  sl::FrameToken* token = nullptr;
  uint32_t token_frame = UINT32_MAX;
  bool simulation_started = false;
  bool present_started = false;
  bool tags_active = false;
  bool reflex_on = false;
  bool configured = false;
  uint32_t frames = 1u;
  uint32_t color_width = 0u;
  uint32_t color_height = 0u;
  uint32_t mvec_depth_width = 0u;
  uint32_t mvec_depth_height = 0u;
  uint32_t back_buffers = 0u;
  uint32_t color_format = 0u;
  uint32_t mvec_format = 0u;
  uint32_t depth_format = 0u;
  uint32_t hudless_format = 0u;
  uint32_t ui_format = 0u;
  bool ui_recomposition = false;
  uint32_t tagged_mode = UINT32_MAX;
  uint32_t frames_to_generate_max = 0u;
  bool logged_present_failure = false;
  bool logged_present_end_failure = false;
  bool logged_state_status = false;
  bool logged_finish_failure = false;
  bool logged_options_failure = false;
};
inline State state;

inline bool Active() {
  return options::frame_generation == static_cast<float>(options::FrameGeneration::DLSS)
      && streamline::state.dlssg_supported
      && streamline::state.latency_supported;
}

inline void OnPresent(command_queue*, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  const std::unique_lock lock(state.mutex);
  const uint32_t ui_mask_mode = static_cast<uint32_t>(
      std::clamp(std::lround(options::dlss_ui_mask), 0L, 2L));
  constexpr std::array<sl::BufferType, 5> tag_types = {
      sl::kBufferTypeDepth,
      sl::kBufferTypeMotionVectors,
      sl::kBufferTypeHUDLessColor,
      sl::kBufferTypeUIColorAndAlpha,
      sl::kBufferTypeUIAlpha,
  };
  const auto withdraw_tags = [&]() -> sl::Result {
    if (!state.tags_active || state.token == nullptr) return sl::Result::eOk;
    return renodx::utils::dlss::owned_streamline::ClearFrameTags(
        streamline::state.api, *state.token, sl::ViewportHandle(0u), tag_types);
  };

  std::optional<upscaling::FrameInputs> frame;
  uint64_t published_frame = UINT64_MAX;
  resource hudless = {};
  resource ui_color_alpha = {};
  resource ui_alpha = {};
  uint32_t back_buffer_width = 0u;
  uint32_t back_buffer_height = 0u;
  format back_buffer_format = format::unknown;
  uint32_t back_buffer_count = 0u;

  const auto apply_options = [&](bool enabled) -> sl::Result {
    sl::DLSSGOptions options = {};
    options.mode = enabled ? sl::DLSSGMode::eOn : sl::DLSSGMode::eOff;
    if (enabled) {
      const uint32_t requested_frames = static_cast<uint32_t>(
          std::max(0L, std::lround(options::dlss_frame_multiplier) - 1L));
      options.numFramesToGenerate = std::clamp(
          requested_frames, 1u, std::max(state.frames_to_generate_max, 1u));
      options.numBackBuffers = back_buffer_count;
      options.mvecDepthWidth = frame->render_width;
      options.mvecDepthHeight = frame->render_height;
      options.colorWidth = back_buffer_width;
      options.colorHeight = back_buffer_height;
      options.colorBufferFormat = static_cast<uint32_t>(back_buffer_format);
      options.mvecBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R16G16_FLOAT);
      options.depthBufferFormat = static_cast<uint32_t>(DXGI_FORMAT_R32_FLOAT);
      options.hudLessBufferFormat = static_cast<uint32_t>(back_buffer_format);
      options.uiBufferFormat = (ui_mask_mode == 2u ? static_cast<uint32_t>(back_buffer_format) : 0u);
      options.enableUserInterfaceRecomposition =
          (ui_mask_mode == 1u ? sl::Boolean::eFalse : sl::Boolean::eTrue);
    }
    const bool changed = state.configured != enabled
                         || (enabled
                             && (state.frames != options.numFramesToGenerate
                                 || state.color_width != options.colorWidth
                                 || state.color_height != options.colorHeight
                                 || state.mvec_depth_width != options.mvecDepthWidth
                                 || state.mvec_depth_height != options.mvecDepthHeight
                                 || state.back_buffers != options.numBackBuffers
                                 || state.color_format != options.colorBufferFormat
                                 || state.mvec_format != options.mvecBufferFormat
                                 || state.depth_format != options.depthBufferFormat
                                 || state.hudless_format != options.hudLessBufferFormat
                                 || state.ui_format != options.uiBufferFormat
                                 || state.ui_recomposition
                                        != (options.enableUserInterfaceRecomposition == sl::Boolean::eTrue)));
    if (!changed) return sl::Result::eOk;
    const auto result = streamline::state.api.set_dlssg_options(sl::ViewportHandle(0u), options);
    if (result != sl::Result::eOk && !state.logged_options_failure) {
      state.logged_options_failure = true;
      renodx::utils::log::e(
          "fate-extra DLSS-G: slDLSSGSetOptions failed (",
          renodx::utils::log::AsHex(static_cast<uint32_t>(result)), ").");
    }
    if (!enabled) {
      state.configured = false;
    } else if (result == sl::Result::eOk) {
      state.configured = true;
      state.frames = options.numFramesToGenerate;
      state.color_width = options.colorWidth;
      state.color_height = options.colorHeight;
      state.mvec_depth_width = options.mvecDepthWidth;
      state.mvec_depth_height = options.mvecDepthHeight;
      state.back_buffers = options.numBackBuffers;
      state.color_format = options.colorBufferFormat;
      state.mvec_format = options.mvecBufferFormat;
      state.depth_format = options.depthBufferFormat;
      state.hudless_format = options.hudLessBufferFormat;
      state.ui_format = options.uiBufferFormat;
      state.ui_recomposition = options.enableUserInterfaceRecomposition == sl::Boolean::eTrue;
    }
    return result;
  };

  if (!Active()) {
    if (!state.configured) return;
    apply_options(false);
    sl::ReflexOptions reflex_options = {};
    reflex_options.mode = sl::ReflexMode::eOff;
    const auto reflex_result = streamline::state.api.set_reflex_options(reflex_options);
    if (reflex_result != sl::Result::eOk) {
      renodx::utils::log::e(
          "fate-extra DLSS-G: slReflexSetOptions off failed (",
          renodx::utils::log::AsHex(static_cast<uint32_t>(reflex_result)), ").");
    }
    const auto clear_result = withdraw_tags();
    if (clear_result != sl::Result::eOk) {
      renodx::utils::log::e(
          "fate-extra DLSS-G: ClearFrameTags failed (",
          renodx::utils::log::AsHex(static_cast<uint32_t>(clear_result)), ").");
    }
    state.tags_active = false;
    state.token = nullptr;
    state.token_frame = UINT32_MAX;
    state.simulation_started = false;
    state.present_started = false;
    state.configured = false;
    state.reflex_on = false;
    return;
  }

  const uint32_t current_frame = static_cast<uint32_t>(upscaling::frame_index);
  {
    const std::shared_lock frame_generation_lock(frame_generation::state.mutex);
    const std::shared_lock upscaling_lock(upscaling::mutex);
    published_frame = frame_generation::state.published_frame;
    hudless = frame_generation::state.hudless;
    ui_color_alpha = frame_generation::state.ui_color_alpha;
    ui_alpha = frame_generation::state.ui_alpha;
    back_buffer_width = frame_generation::state.width;
    back_buffer_height = frame_generation::state.height;
    back_buffer_format = frame_generation::state.output_format;
    back_buffer_count = static_cast<uint32_t>(frame_generation::state.back_buffers.size());
    if (upscaling::frame_inputs) frame = *upscaling::frame_inputs;
  }

  const bool base_usable = frame.has_value()
                           && frame->camera.camera_matrices_valid
                           && frame->camera.projection_valid
                           && frame->camera.camera.valid
                           && published_frame == current_frame
                           && hudless.handle != 0u
                           && frame->depth.handle != 0u
                           && frame->motion.handle != 0u;
  const bool ui_usable = (ui_mask_mode == 2u ? ui_color_alpha.handle != 0u : ui_alpha.handle != 0u);
  const bool usable = base_usable && ui_usable;

  const auto fail = [&](const char* step, sl::Result result) {
    if (!state.logged_present_failure) {
      state.logged_present_failure = true;
      renodx::utils::log::e(
          "fate-extra DLSS-G: ", step, " failed (",
          renodx::utils::log::AsHex(static_cast<uint32_t>(result)), ").");
    }
    withdraw_tags();
    state.tags_active = false;
    state.token = nullptr;
    state.token_frame = UINT32_MAX;
    state.simulation_started = false;
    state.present_started = false;
  };

  if (!state.reflex_on) {
    sl::ReflexOptions reflex_options = {};
    reflex_options.mode = sl::ReflexMode::eLowLatency;
    const auto result = streamline::state.api.set_reflex_options(reflex_options);
    if (result != sl::Result::eOk) {
      fail("slReflexSetOptions", result);
      return;
    }
    state.reflex_on = true;
  }

  if (state.token == nullptr || state.token_frame != current_frame) {
    auto result = streamline::state.api.get_new_frame_token(state.token, &current_frame);
    if (result == sl::Result::eOk && state.token == nullptr) {
      result = sl::Result::eErrorInvalidState;
    }
    if (result != sl::Result::eOk) {
      fail("slGetNewFrameToken", result);
      return;
    }
    state.token_frame = current_frame;
    state.simulation_started = false;
  }

  if (state.simulation_started) {
    const auto result = streamline::state.api.set_pcl_marker(
        sl::PCLMarker::eSimulationEnd, *state.token);
    if (result != sl::Result::eOk) {
      fail("SimulationEnd", result);
      return;
    }
    state.simulation_started = false;
  }
  {
    const auto result = streamline::state.api.set_pcl_marker(
        sl::PCLMarker::eRenderSubmitStart, *state.token);
    if (result != sl::Result::eOk) {
      fail("RenderSubmitStart", result);
      return;
    }
  }

  const bool mask_view_on = options::dlss_ui_mask_view != 0.f;
  if (usable && !mask_view_on) {
    if (streamline::state.constants_frame != current_frame) {
      const auto result = renodx::utils::dlss::owned_streamline::SetFrameConstants(
          streamline::state.api, *state.token, sl::ViewportHandle(0u), frame->camera);
      if (result != sl::Result::eOk) {
        fail("SetFrameConstants", result);
        return;
      }
    }
    if (state.tags_active && state.tagged_mode != ui_mask_mode) {
      const auto result = withdraw_tags();
      if (result != sl::Result::eOk) {
        fail("ClearFrameTags", result);
        return;
      }
      state.tags_active = false;
    }
    constexpr uint32_t shader_resource_state = static_cast<uint32_t>(
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    using renodx::utils::dlss::owned_streamline::FrameResource;
    const resource ui_resource = (ui_mask_mode == 2u ? ui_color_alpha : ui_alpha);
    const sl::BufferType ui_type =
        (ui_mask_mode == 2u ? sl::kBufferTypeUIColorAndAlpha : sl::kBufferTypeUIAlpha);
    const std::array<FrameResource, 4> resources = {
        FrameResource{
            .native = reinterpret_cast<void*>(frame->depth.handle),
            .state = static_cast<uint32_t>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            .type = sl::kBufferTypeDepth,
            .lifecycle = sl::ResourceLifecycle::eValidUntilPresent,
            .width = frame->render_width,
            .height = frame->render_height},
        FrameResource{
            .native = reinterpret_cast<void*>(frame->motion.handle),
            .state = static_cast<uint32_t>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            .type = sl::kBufferTypeMotionVectors,
            .lifecycle = sl::ResourceLifecycle::eValidUntilPresent,
            .width = frame->render_width,
            .height = frame->render_height},
        FrameResource{
            .native = reinterpret_cast<void*>(hudless.handle),
            .state = shader_resource_state,
            .type = sl::kBufferTypeHUDLessColor,
            .lifecycle = sl::ResourceLifecycle::eValidUntilPresent,
            .width = back_buffer_width,
            .height = back_buffer_height},
        FrameResource{
            .native = reinterpret_cast<void*>(ui_resource.handle),
            .state = shader_resource_state,
            .type = ui_type,
            .lifecycle = sl::ResourceLifecycle::eValidUntilPresent,
            .width = back_buffer_width,
            .height = back_buffer_height},
    };
    const auto tags_result = renodx::utils::dlss::owned_streamline::SetFrameTags(
        streamline::state.api, *state.token, sl::ViewportHandle(0u), resources);
    if (tags_result != sl::Result::eOk) {
      fail("SetFrameTags", tags_result);
      return;
    }
    state.tags_active = true;
    state.tagged_mode = ui_mask_mode;
    const auto options_result = apply_options(true);
    if (options_result != sl::Result::eOk) {
      fail("slDLSSGSetOptions", options_result);
      return;
    }
  } else {
    if (mask_view_on) {
      const auto options_result = apply_options(false);
      if (options_result != sl::Result::eOk) {
        fail("slDLSSGSetOptions", options_result);
        return;
      }
    }
    if (state.tags_active) {
      const auto result = withdraw_tags();
      if (result != sl::Result::eOk) {
        fail("ClearFrameTags", result);
        return;
      }
      state.tags_active = false;
    }
  }

  {
    auto result = streamline::state.api.set_pcl_marker(
        sl::PCLMarker::eRenderSubmitEnd, *state.token);
    if (result != sl::Result::eOk) {
      fail("RenderSubmitEnd", result);
      return;
    }
    result = streamline::state.api.set_pcl_marker(
        sl::PCLMarker::ePresentStart, *state.token);
    if (result != sl::Result::eOk) {
      fail("PresentStart", result);
      return;
    }
  }
  state.present_started = true;
}

inline void OnFinishPresent(command_queue*, swapchain*) {
  const std::unique_lock lock(state.mutex);
  if (state.present_started && state.token != nullptr) {
    const auto result = streamline::state.api.set_pcl_marker(
        sl::PCLMarker::ePresentEnd, *state.token);
    if (result != sl::Result::eOk && !state.logged_present_end_failure) {
      state.logged_present_end_failure = true;
      renodx::utils::log::e(
          "fate-extra DLSS-G: PresentEnd failed (",
          renodx::utils::log::AsHex(static_cast<uint32_t>(result)), ").");
    }
    state.present_started = false;
  }

  if (streamline::state.api.get_dlssg_state != nullptr) {
    sl::DLSSGState dlssg_state = {};
    const auto result = streamline::state.api.get_dlssg_state(
        sl::ViewportHandle(0u), dlssg_state, nullptr);
    if (result != sl::Result::eOk) {
      if (!state.logged_state_status) {
        state.logged_state_status = true;
        renodx::utils::log::e(
            "fate-extra DLSS-G: slDLSSGGetState failed (",
            renodx::utils::log::AsHex(static_cast<uint32_t>(result)), ").");
      }
    } else {
      if (state.frames_to_generate_max != dlssg_state.numFramesToGenerateMax) {
        state.frames_to_generate_max = dlssg_state.numFramesToGenerateMax;
        auto* multiplier = renodx::utils::settings::FindSetting("DlssFrameMultiplier");
        if (multiplier != nullptr) {
          multiplier->max = static_cast<float>(dlssg_state.numFramesToGenerateMax + 1u);
        }
      }
      options::dlss_frames_to_generate_max = dlssg_state.numFramesToGenerateMax;
      if (dlssg_state.status != sl::DLSSGStatus::eOk && !state.logged_state_status) {
        state.logged_state_status = true;
        renodx::utils::log::e(
            "fate-extra DLSS-G: DLSS-G status ",
            renodx::utils::log::AsHex(static_cast<uint32_t>(dlssg_state.status)), ".");
      }
    }
  }

  if (Active()) {
    const uint32_t next_frame = static_cast<uint32_t>(upscaling::frame_index);
    const auto log_failure = [&](const char* step, sl::Result result) {
      if (state.logged_finish_failure) return;
      state.logged_finish_failure = true;
      renodx::utils::log::e(
          "fate-extra DLSS-G: ", step, " failed (",
          renodx::utils::log::AsHex(static_cast<uint32_t>(result)), ").");
    };
    auto result = streamline::state.api.get_new_frame_token(state.token, &next_frame);
    if (result == sl::Result::eOk && state.token == nullptr) {
      result = sl::Result::eErrorInvalidState;
    }
    if (result != sl::Result::eOk) {
      log_failure("slGetNewFrameToken", result);
      state.token = nullptr;
      state.token_frame = UINT32_MAX;
      state.simulation_started = false;
    } else {
      result = streamline::state.api.reflex_sleep(*state.token);
      if (result != sl::Result::eOk) {
        log_failure("slReflexSleep", result);
        state.token = nullptr;
        state.token_frame = UINT32_MAX;
        state.simulation_started = false;
      } else {
        result = streamline::state.api.set_pcl_marker(
            sl::PCLMarker::eSimulationStart, *state.token);
        if (result != sl::Result::eOk) {
          log_failure("SimulationStart", result);
          state.token = nullptr;
          state.token_frame = UINT32_MAX;
          state.simulation_started = false;
        } else {
          state.token_frame = next_frame;
          state.simulation_started = true;
        }
      }
    }
  }

}

inline void OnDestroyDevice(device* dev) {
  const std::unique_lock lock(state.mutex);
  if (dev != streamline::state.device) return;
  if (state.configured) {
    sl::DLSSGOptions options = {};
    options.mode = sl::DLSSGMode::eOff;
    const auto result = streamline::state.api.set_dlssg_options(
        sl::ViewportHandle(0u), options);
    if (result != sl::Result::eOk) {
      renodx::utils::log::e(
          "fate-extra DLSS-G: slDLSSGSetOptions off failed (",
          renodx::utils::log::AsHex(static_cast<uint32_t>(result)), ").");
    }
  }
  state.token = nullptr;
  state.token_frame = UINT32_MAX;
  state.simulation_started = false;
  state.present_started = false;
  state.tags_active = false;
  state.reflex_on = false;
  state.configured = false;
  state.frames = 1u;
  state.color_width = 0u;
  state.color_height = 0u;
  state.mvec_depth_width = 0u;
  state.mvec_depth_height = 0u;
  state.back_buffers = 0u;
  state.color_format = 0u;
  state.mvec_format = 0u;
  state.depth_format = 0u;
  state.hudless_format = 0u;
  state.ui_format = 0u;
  state.ui_recomposition = false;
  state.tagged_mode = UINT32_MAX;
  state.frames_to_generate_max = 0u;
  state.logged_present_failure = false;
  state.logged_present_end_failure = false;
  state.logged_state_status = false;
  state.logged_finish_failure = false;
  state.logged_options_failure = false;
  options::dlss_frames_to_generate_max = 0u;
}

}  // namespace fate_extra::frame_generation::dlssg
