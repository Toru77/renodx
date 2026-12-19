#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <vector>

#include <embed/ui_extract.h>
#include <embed/ui_mask.h>
#include <include/reshade.hpp>

#include "../../../utils/bitwise.hpp"
#include "../../../utils/log.hpp"
#include "../../../utils/resource.hpp"
#include "../../../utils/state.hpp"
#include "../../../utils/swapchain.hpp"
#include "../options.hpp"
#include "../presentation.hpp"
#include "../upscaling/upscaling.hpp"

namespace fate_extra::frame_generation {

using namespace reshade::api;

struct EncodeParameters {
  uint32_t encode_mode = 1u;
  uint32_t tone_map_type = 1u;
  float peak_nits = 1000.f;
  float diffuse_nits = 203.f;
  float graphics_white_nits = 203.f;
  uint32_t gamma_correction = 1u;
  uint32_t working_space = 0u;
  uint32_t tone_map_scaling = 0u;
};

struct State {
  std::shared_mutex mutex;
  swapchain* chain = nullptr;
  device* owner = nullptr;
  command_queue* queue = nullptr;
  std::vector<resource> back_buffers;
  resource scene_target = {};
  resource scene_clone = {};
  bool final_captured = false;
  bool encode_pending = false;
  uint32_t width = 0u;
  uint32_t height = 0u;
  format capture_format = format::unknown;
  format output_format = format::unknown;
  EncodeParameters parameters = {};
  uint64_t published_frame = UINT64_MAX;
  uint32_t present_count = 0u;
  resource hudless_capture = {};
  resource_view hudless_capture_srv = {};
  resource final_capture = {};
  resource_view final_capture_srv = {};
  resource hudless = {};
  resource_view hudless_uav = {};
  resource_view hudless_srv = {};
  resource ui_color_alpha = {};
  resource_view ui_color_alpha_uav = {};
  resource_view ui_color_alpha_srv = {};
  resource frame_copy = {};
  resource_view frame_copy_srv = {};
  resource ui_alpha = {};
  resource_view ui_alpha_uav = {};
  resource_view ui_alpha_srv = {};
  resource mask_view = {};
  resource_view mask_view_uav = {};
  pipeline_layout layout = {};
  pipeline ui_extract = {};
  pipeline_layout ui_mask_layout = {};
  pipeline ui_mask = {};

  void ReleaseTextures(device* dev) {
    if (dev != nullptr) {
      if (hudless_capture_srv.handle) dev->destroy_resource_view(hudless_capture_srv);
      if (final_capture_srv.handle) dev->destroy_resource_view(final_capture_srv);
      if (hudless_uav.handle) dev->destroy_resource_view(hudless_uav);
      if (hudless_srv.handle) dev->destroy_resource_view(hudless_srv);
      if (ui_color_alpha_uav.handle) dev->destroy_resource_view(ui_color_alpha_uav);
      if (ui_color_alpha_srv.handle) dev->destroy_resource_view(ui_color_alpha_srv);
      if (frame_copy_srv.handle) dev->destroy_resource_view(frame_copy_srv);
      if (ui_alpha_uav.handle) dev->destroy_resource_view(ui_alpha_uav);
      if (ui_alpha_srv.handle) dev->destroy_resource_view(ui_alpha_srv);
      if (mask_view_uav.handle) dev->destroy_resource_view(mask_view_uav);
      if (hudless_capture.handle) dev->destroy_resource(hudless_capture);
      if (final_capture.handle) dev->destroy_resource(final_capture);
      if (hudless.handle) dev->destroy_resource(hudless);
      if (ui_color_alpha.handle) dev->destroy_resource(ui_color_alpha);
      if (frame_copy.handle) dev->destroy_resource(frame_copy);
      if (ui_alpha.handle) dev->destroy_resource(ui_alpha);
      if (mask_view.handle) dev->destroy_resource(mask_view);
    }
    hudless_capture = {};
    hudless_capture_srv = {};
    final_capture = {};
    final_capture_srv = {};
    hudless = {};
    hudless_uav = {};
    hudless_srv = {};
    ui_color_alpha = {};
    ui_color_alpha_uav = {};
    ui_color_alpha_srv = {};
    frame_copy = {};
    frame_copy_srv = {};
    ui_alpha = {};
    ui_alpha_uav = {};
    ui_alpha_srv = {};
    mask_view = {};
    mask_view_uav = {};
    width = 0u;
    height = 0u;
    capture_format = format::unknown;
    output_format = format::unknown;
  }

  void ReleaseAll(device* dev) {
    ReleaseTextures(dev);
    if (dev != nullptr) {
      if (ui_extract.handle) dev->destroy_pipeline(ui_extract);
      if (ui_mask.handle) dev->destroy_pipeline(ui_mask);
      if (layout.handle) dev->destroy_pipeline_layout(layout);
      if (ui_mask_layout.handle) dev->destroy_pipeline_layout(ui_mask_layout);
    }
    ui_extract = {};
    ui_mask = {};
    layout = {};
    ui_mask_layout = {};
    chain = nullptr;
    owner = nullptr;
    queue = nullptr;
    back_buffers.clear();
    scene_target = {};
    scene_clone = {};
    final_captured = false;
    encode_pending = false;
    published_frame = UINT64_MAX;
  }
};
inline State state;

inline EncodeParameters ReadEncodeParameters(swapchain* chain) {
  const auto read_float = [](const char* section, const char* key, float fallback) {
    float value = 0.f;
    return reshade::get_config_value(nullptr, section, key, value) ? value : fallback;
  };
  EncodeParameters parameters;
  parameters.tone_map_type = static_cast<uint32_t>(
      std::lround(read_float("renodx-preset1", "ToneMapType", 1.f)));
  const float peak = read_float("renodx-preset1", "ToneMapPeakNits", 47.f);
  if (peak == 47.f) {
    const auto display_peak = renodx::utils::swapchain::GetPeakNits(chain);
    parameters.peak_nits = display_peak.has_value() ? *display_peak : 1000.f;
  } else {
    parameters.peak_nits = peak;
  }
  parameters.diffuse_nits = read_float("renodx-preset1", "ToneMapGameNits", 203.f);
  parameters.graphics_white_nits = read_float("renodx-preset1", "ToneMapUINits", 203.f);
  parameters.gamma_correction = read_float("renodx-preset1", "ToneMapGammaCorrection", 1.f) != 0.f ? 1u : 0u;
  parameters.working_space = read_float("renodx-preset1", "ToneMapGammaCorrectionWorkingSpace", 0.f) != 0.f ? 1u : 0u;
  parameters.tone_map_scaling = static_cast<uint32_t>(
      std::lround(read_float("renodx-preset1", "ToneMapScaling", 0.f)));
  parameters.encode_mode = read_float("renodx", "Upgrade_UseSCRGB", 0.f) != 0.f ? 2u : 1u;
  return parameters;
}

inline bool EnsureResources(device* dev, resource capture_source, resource back_buffer) {
  if (dev == nullptr || capture_source.handle == 0u || back_buffer.handle == 0u) return false;
  const auto capture_desc = dev->get_resource_desc(capture_source);
  const auto output_desc = dev->get_resource_desc(back_buffer);
  const uint32_t width = output_desc.texture.width;
  const uint32_t height = output_desc.texture.height;
  const auto capture_format = capture_desc.texture.format;
  const auto output_format = output_desc.texture.format;
  const bool dlss_ui_mask =
      options::startup_frame_generation == static_cast<float>(options::FrameGeneration::DLSS);
  if (state.hudless_capture.handle == 0u || state.width != width || state.height != height
      || state.capture_format != capture_format || state.output_format != output_format) {
    state.ReleaseTextures(dev);
    const auto capture_view_format = format_is_typeless(capture_format)
                                         ? format_to_default_typed(capture_format)
                                         : capture_format;
    const auto output_view_format = format_is_typeless(output_format)
                                        ? format_to_default_typed(output_format)
                                        : output_format;
    if (!dev->create_resource(
            resource_desc(width, height, 1, 1, capture_format, 1, memory_heap::gpu_only,
                          resource_usage::copy_dest | resource_usage::shader_resource),
            nullptr, resource_usage::shader_resource, &state.hudless_capture)
        || !dev->create_resource_view(state.hudless_capture, resource_usage::shader_resource,
                                      resource_view_desc(capture_view_format), &state.hudless_capture_srv)
        || !dev->create_resource(
            resource_desc(width, height, 1, 1, capture_format, 1, memory_heap::gpu_only,
                          resource_usage::copy_dest | resource_usage::shader_resource),
            nullptr, resource_usage::shader_resource, &state.final_capture)
        || !dev->create_resource_view(state.final_capture, resource_usage::shader_resource,
                                      resource_view_desc(capture_view_format), &state.final_capture_srv)
        || !dev->create_resource(
            resource_desc(width, height, 1, 1, output_format, 1, memory_heap::gpu_only,
                          resource_usage::unordered_access | resource_usage::shader_resource),
            nullptr, resource_usage::shader_resource, &state.hudless)
        || !dev->create_resource_view(state.hudless, resource_usage::unordered_access,
                                      resource_view_desc(output_view_format), &state.hudless_uav)
        || !dev->create_resource(
            resource_desc(width, height, 1, 1, output_format, 1, memory_heap::gpu_only,
                          resource_usage::unordered_access | resource_usage::shader_resource),
            nullptr, resource_usage::shader_resource, &state.ui_color_alpha)
        || !dev->create_resource_view(state.ui_color_alpha, resource_usage::unordered_access,
                                      resource_view_desc(output_view_format), &state.ui_color_alpha_uav)
        || (dlss_ui_mask
            && (!dev->create_resource(
                    resource_desc(width, height, 1, 1, output_format, 1, memory_heap::gpu_only,
                                  resource_usage::copy_dest | resource_usage::shader_resource),
                    nullptr, resource_usage::shader_resource, &state.frame_copy)
                || !dev->create_resource_view(state.frame_copy, resource_usage::shader_resource,
                                              resource_view_desc(output_view_format), &state.frame_copy_srv)
                || !dev->create_resource_view(state.hudless, resource_usage::shader_resource,
                                              resource_view_desc(output_view_format), &state.hudless_srv)
                || !dev->create_resource_view(state.ui_color_alpha, resource_usage::shader_resource,
                                              resource_view_desc(output_view_format), &state.ui_color_alpha_srv)
                || !dev->create_resource(
                    resource_desc(width, height, 1, 1, format::r8_unorm, 1, memory_heap::gpu_only,
                                  resource_usage::unordered_access | resource_usage::shader_resource),
                    nullptr, resource_usage::shader_resource, &state.ui_alpha)
                || !dev->create_resource_view(state.ui_alpha, resource_usage::unordered_access,
                                              resource_view_desc(format::r8_unorm), &state.ui_alpha_uav)
                || !dev->create_resource_view(state.ui_alpha, resource_usage::shader_resource,
                                              resource_view_desc(format::r8_unorm), &state.ui_alpha_srv)))) {
      static bool logged_texture_failure = false;
      if (!logged_texture_failure) {
        logged_texture_failure = true;
        renodx::utils::log::e("fate-extra frame generation: texture allocation failed.");
      }
      state.ReleaseTextures(dev);
      return false;
    }
    state.width = width;
    state.height = height;
    state.capture_format = capture_format;
    state.output_format = output_format;
  }
  if (state.layout.handle == 0u) {
    const std::array<pipeline_layout_param, 3> params = {
        pipeline_layout_param(descriptor_range{
            .count = 2, .type = descriptor_type::texture_shader_resource_view}),
        pipeline_layout_param(descriptor_range{
            .count = 2, .type = descriptor_type::texture_unordered_access_view}),
        pipeline_layout_param(constant_range{
            .count = static_cast<uint32_t>(sizeof(EncodeParameters) / sizeof(uint32_t)),
            .visibility = shader_stage::all_compute}),
    };
    if (!dev->create_pipeline_layout(static_cast<uint32_t>(params.size()), params.data(), &state.layout)) {
      static bool logged_layout_failure = false;
      if (!logged_layout_failure) {
        logged_layout_failure = true;
        renodx::utils::log::e("fate-extra frame generation: pipeline layout creation failed.");
      }
      return false;
    }
    shader_desc shader = {.code = __ui_extract.data(), .code_size = __ui_extract.size()};
    const pipeline_subobject subobject = {
        .type = pipeline_subobject_type::compute_shader,
        .count = 1,
        .data = &shader,
    };
    if (!dev->create_pipeline(state.layout, 1, &subobject, &state.ui_extract)) {
      dev->destroy_pipeline_layout(state.layout);
      state.layout = {};
      static bool logged_pipeline_failure = false;
      if (!logged_pipeline_failure) {
        logged_pipeline_failure = true;
        renodx::utils::log::e("fate-extra frame generation: pipeline creation failed.");
      }
      return false;
    }
  }
  if (dlss_ui_mask && state.ui_mask_layout.handle == 0u) {
    const std::array<pipeline_layout_param, 3> params = {
        pipeline_layout_param(descriptor_range{
            .count = 3, .type = descriptor_type::texture_shader_resource_view}),
        pipeline_layout_param(descriptor_range{
            .count = 2, .type = descriptor_type::texture_unordered_access_view}),
        pipeline_layout_param(constant_range{
            .count = 1,
            .visibility = shader_stage::all_compute}),
    };
    if (!dev->create_pipeline_layout(static_cast<uint32_t>(params.size()), params.data(), &state.ui_mask_layout)) {
      state.ui_mask_layout = {};
      static bool logged_mask_layout_failure = false;
      if (!logged_mask_layout_failure) {
        logged_mask_layout_failure = true;
        renodx::utils::log::e("fate-extra frame generation: UI mask pipeline layout creation failed.");
      }
    } else {
      shader_desc shader = {.code = __ui_mask.data(), .code_size = __ui_mask.size()};
      const pipeline_subobject subobject = {
          .type = pipeline_subobject_type::compute_shader,
          .count = 1,
          .data = &shader,
      };
      if (!dev->create_pipeline(state.ui_mask_layout, 1, &subobject, &state.ui_mask)) {
        dev->destroy_pipeline_layout(state.ui_mask_layout);
        state.ui_mask_layout = {};
        static bool logged_mask_pipeline_failure = false;
        if (!logged_mask_pipeline_failure) {
          logged_mask_pipeline_failure = true;
          renodx::utils::log::e("fate-extra frame generation: UI mask pipeline creation failed.");
        }
      }
    }
  }
  return true;
}

inline void OnInitSwapchain(swapchain* swapchain, bool) {
  if (options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) return;
  if (swapchain == nullptr) return;
  auto* dev = swapchain->get_device();
  if (dev == nullptr) return;
  const std::unique_lock lock(state.mutex);
  state.owner = dev;
  state.chain = swapchain;
  state.queue = nullptr;
  state.parameters = ReadEncodeParameters(swapchain);
  state.present_count = 0u;
  state.back_buffers.clear();
  const uint32_t count = swapchain->get_back_buffer_count();
  state.back_buffers.reserve(count);
  for (uint32_t i = 0u; i < count; ++i) {
    state.back_buffers.push_back(swapchain->get_back_buffer(i));
  }
  if (state.hudless_capture.handle != 0u && !state.back_buffers.empty()) {
    const auto desc = dev->get_resource_desc(state.back_buffers.front());
    if (state.width != desc.texture.width || state.height != desc.texture.height
        || state.output_format != desc.texture.format) {
      state.ReleaseTextures(dev);
    }
  }
}

inline void OnDestroySwapchain(swapchain* swapchain, bool) {
  if (options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) return;
  if (swapchain == nullptr) return;
  const std::unique_lock lock(state.mutex);
  if (state.chain != swapchain) return;
  if (state.queue != nullptr) state.queue->wait_idle();
  state.ReleaseAll(state.owner);
}

inline void OnDestroyDevice(device* dev) {
  if (options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) return;
  const std::unique_lock lock(state.mutex);
  if (state.owner == nullptr) return;
  if (dev != nullptr && state.owner != dev) return;
  if (state.queue != nullptr) state.queue->wait_idle();
  state.ReleaseAll(state.owner);
}

inline void OnFinalEncodeDrawn(command_list* list) {
  if (options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) return;
  if (list == nullptr) return;
  const std::unique_lock lock(state.mutex);
  if (state.chain == nullptr) return;
  auto* dev = list->get_device();
  if (dev == nullptr) return;
  const auto render_target_view = renodx::utils::state::GetRenderTarget(list, 0u);
  if (render_target_view.handle == 0u) return;
  const auto render_target = renodx::utils::resource::GetResourceFromView(dev, render_target_view);
  if (render_target.handle == 0u) return;
  const auto back_buffer = state.chain->get_current_back_buffer();
  if (back_buffer.handle == 0u) return;
  const auto render_target_desc = dev->get_resource_desc(render_target);
  const auto back_buffer_desc = dev->get_resource_desc(back_buffer);
  if (render_target_desc.texture.width != back_buffer_desc.texture.width
      || render_target_desc.texture.height != back_buffer_desc.texture.height) {
    return;
  }
  resource scene_clone = {};
  if (auto* actual = presentation::ResolveRenderTargetDescriptor(render_target_view.handle); actual != nullptr) {
    const resource actual_resource = {reinterpret_cast<uintptr_t>(actual)};
    if (actual_resource.handle != render_target.handle) {
      const auto actual_desc = dev->get_resource_desc(actual_resource);
      if (actual_desc.texture.width == render_target_desc.texture.width
          && actual_desc.texture.height == render_target_desc.texture.height) {
        scene_clone = actual_resource;
      }
    }
  }
  state.scene_target = render_target;
  state.scene_clone = scene_clone;
  const auto source = (scene_clone.handle != 0u) ? scene_clone : render_target;
  if (!EnsureResources(dev, source, back_buffer)) return;
  list->barrier(source, resource_usage::render_target, resource_usage::copy_source);
  list->barrier(state.hudless_capture, resource_usage::shader_resource, resource_usage::copy_dest);
  list->copy_resource(source, state.hudless_capture);
  state.encode_pending = true;
  list->barrier(state.hudless_capture, resource_usage::copy_dest, resource_usage::shader_resource);
  list->barrier(source, resource_usage::copy_source, resource_usage::render_target);
}

inline void OnBarrier(
    command_list* list,
    uint32_t count,
    const resource* resources,
    const resource_usage* old_states,
    const resource_usage* new_states) {
  if (options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) return;
  if (list == nullptr || count == 0u || resources == nullptr || old_states == nullptr
      || new_states == nullptr) {
    return;
  }
  const std::unique_lock lock(state.mutex);
  if (state.scene_target.handle == 0u || state.scene_clone.handle == 0u) return;
  for (uint32_t i = 0u; i < count; ++i) {
    if (resources[i].handle != state.scene_target.handle) continue;
    const bool leaves_render_target =
        renodx::utils::bitwise::HasFlag(old_states[i], resource_usage::render_target)
        && !renodx::utils::bitwise::HasFlag(new_states[i], resource_usage::render_target);
    if (!leaves_render_target) continue;
    if (!state.encode_pending) continue;
    if (state.final_capture.handle == 0u) return;
    list->barrier(state.scene_clone, resource_usage::render_target, resource_usage::copy_source);
    list->barrier(state.final_capture, resource_usage::shader_resource, resource_usage::copy_dest);
    list->copy_resource(state.scene_clone, state.final_capture);
    list->barrier(state.final_capture, resource_usage::copy_dest, resource_usage::shader_resource);
    list->barrier(state.scene_clone, resource_usage::copy_source, resource_usage::render_target);
    state.final_captured = true;
    state.encode_pending = false;
    return;
  }
}

inline void OnPresent(command_queue* queue, swapchain* swapchain, const rect*, const rect*, uint32_t, const rect*) {
  if (options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) return;
  if (queue == nullptr || swapchain == nullptr) return;
  const std::unique_lock lock(state.mutex);
  auto* dev = queue->get_device();
  if (dev == nullptr || state.chain != swapchain || state.owner != dev) return;
  state.queue = queue;
  if (++state.present_count >= 120u) {
    state.present_count = 0u;
    state.parameters = ReadEncodeParameters(swapchain);
  }
  command_list* commands = queue->get_immediate_command_list();
  if (commands == nullptr) return;
  const auto back_buffer = swapchain->get_current_back_buffer();
  if (back_buffer.handle == 0u) return;
  if (state.scene_target.handle == 0u) return;
  const bool cloned = state.scene_clone.handle != 0u;
  const auto capture_source = (cloned ? state.scene_clone : state.scene_target);
  if (!EnsureResources(dev, capture_source, back_buffer)) return;
  if (cloned) {
    if (!state.final_captured) return;
  } else {
    commands->barrier(state.scene_target, resource_usage::present, resource_usage::copy_source);
    commands->barrier(state.final_capture, resource_usage::shader_resource, resource_usage::copy_dest);
    commands->copy_resource(state.scene_target, state.final_capture);
    commands->barrier(state.final_capture, resource_usage::copy_dest, resource_usage::shader_resource);
    commands->barrier(state.scene_target, resource_usage::copy_source, resource_usage::present);
  }

  commands->barrier(state.hudless, resource_usage::shader_resource, resource_usage::unordered_access);
  commands->barrier(state.ui_color_alpha, resource_usage::shader_resource, resource_usage::unordered_access);
  const std::array<resource_view, 2> srvs = {state.hudless_capture_srv, state.final_capture_srv};
  commands->push_descriptors(shader_stage::all_compute, state.layout, 0u,
                             descriptor_table_update{
                                 .table = {},
                                 .binding = 0u,
                                 .array_offset = 0u,
                                 .count = 2u,
                                 .type = descriptor_type::texture_shader_resource_view,
                                 .descriptors = srvs.data(),
                             });
  const std::array<resource_view, 2> uavs = {state.hudless_uav, state.ui_color_alpha_uav};
  commands->push_descriptors(shader_stage::all_compute, state.layout, 1u,
                             descriptor_table_update{
                                 .table = {},
                                 .binding = 0u,
                                 .array_offset = 0u,
                                 .count = 2u,
                                 .type = descriptor_type::texture_unordered_access_view,
                                 .descriptors = uavs.data(),
                             });
  commands->bind_pipeline(pipeline_stage::all_compute, state.ui_extract);
  auto parameters = state.parameters;
  if (!cloned) parameters.encode_mode = 0u;
  commands->push_constants(shader_stage::all_compute, state.layout, 2u, 0u,
                           static_cast<uint32_t>(sizeof(EncodeParameters) / sizeof(uint32_t)), &parameters);
  commands->dispatch((state.width + 7u) / 8u, (state.height + 7u) / 8u, 1u);
  state.final_captured = false;
  commands->barrier(state.hudless, resource_usage::unordered_access, resource_usage::shader_resource);
  commands->barrier(state.ui_color_alpha, resource_usage::unordered_access, resource_usage::shader_resource);
  state.published_frame = upscaling::frame_index;
  queue->flush_immediate_command_list();
}

inline void OnReshadePresent(effect_runtime* runtime) {
  if (options::frame_generation != static_cast<float>(options::FrameGeneration::DLSS)) return;
  if (runtime == nullptr) return;
  const std::unique_lock lock(state.mutex);
  auto* dev = state.owner;
  if (dev == nullptr || runtime->get_device() != dev) return;
  const auto back_buffer = runtime->get_current_back_buffer();
  if (back_buffer.handle == 0u) return;
  const auto back_buffer_desc = dev->get_resource_desc(back_buffer);
  if (back_buffer_desc.texture.width != state.width || back_buffer_desc.texture.height != state.height
      || back_buffer_desc.texture.format != state.output_format) {
    return;
  }
  {
    const std::shared_lock upscaling_lock(upscaling::mutex);
    if (upscaling::frame_index == 0u || state.published_frame == UINT64_MAX
        || state.published_frame != upscaling::frame_index - 1u) {
      return;
    }
  }
  if (state.frame_copy.handle == 0u || state.frame_copy_srv.handle == 0u
      || state.hudless_srv.handle == 0u || state.ui_color_alpha.handle == 0u
      || state.ui_color_alpha_uav.handle == 0u || state.ui_color_alpha_srv.handle == 0u
      || state.ui_alpha.handle == 0u || state.ui_alpha_uav.handle == 0u
      || state.ui_mask_layout.handle == 0u || state.ui_mask.handle == 0u) {
    return;
  }
  auto* queue = runtime->get_command_queue();
  if (queue == nullptr) return;
  command_list* commands = queue->get_immediate_command_list();
  if (commands == nullptr) return;

  const bool show_mask = options::dlss_ui_mask_view != 0.f;
  if (show_mask && state.mask_view.handle == 0u) {
    const auto view_format = format_is_typeless(state.output_format)
                                 ? format_to_default_typed(state.output_format)
                                 : state.output_format;
    if (!dev->create_resource(
            resource_desc(state.width, state.height, 1, 1, state.output_format, 1, memory_heap::gpu_only,
                          resource_usage::unordered_access | resource_usage::copy_source),
            nullptr, resource_usage::unordered_access, &state.mask_view)
        || !dev->create_resource_view(state.mask_view, resource_usage::unordered_access,
                                      resource_view_desc(view_format), &state.mask_view_uav)) {
      if (state.mask_view_uav.handle) {
        dev->destroy_resource_view(state.mask_view_uav);
        state.mask_view_uav = {};
      }
      if (state.mask_view.handle) {
        dev->destroy_resource(state.mask_view);
        state.mask_view = {};
      }
      static bool logged_mask_view_failure = false;
      if (!logged_mask_view_failure) {
        logged_mask_view_failure = true;
        renodx::utils::log::e("fate-extra frame generation: UI mask view allocation failed.");
      }
    }
  }
  const bool write_mask_view =
      show_mask && state.mask_view.handle != 0u && state.mask_view_uav.handle != 0u;

  commands->barrier(back_buffer, resource_usage::present, resource_usage::copy_source);
  commands->barrier(state.frame_copy, resource_usage::shader_resource, resource_usage::copy_dest);
  commands->copy_resource(back_buffer, state.frame_copy);
  commands->barrier(state.frame_copy, resource_usage::copy_dest, resource_usage::shader_resource);
  commands->barrier(back_buffer, resource_usage::copy_source, resource_usage::present);

  commands->barrier(state.ui_alpha, resource_usage::shader_resource, resource_usage::unordered_access);
  if (!write_mask_view) {
    commands->barrier(state.ui_color_alpha, resource_usage::shader_resource, resource_usage::unordered_access);
  }
  const std::array<resource_view, 3> srvs = {
      state.frame_copy_srv,
      state.hudless_srv,
      (write_mask_view ? state.ui_color_alpha_srv : state.frame_copy_srv),
  };
  commands->push_descriptors(shader_stage::all_compute, state.ui_mask_layout, 0u,
                             descriptor_table_update{
                                 .table = {},
                                 .binding = 0u,
                                 .array_offset = 0u,
                                 .count = 3u,
                                 .type = descriptor_type::texture_shader_resource_view,
                                 .descriptors = srvs.data(),
                             });
  const std::array<resource_view, 2> uavs = {
      state.ui_alpha_uav,
      (write_mask_view ? state.mask_view_uav : state.ui_color_alpha_uav),
  };
  commands->push_descriptors(shader_stage::all_compute, state.ui_mask_layout, 1u,
                             descriptor_table_update{
                                 .table = {},
                                 .binding = 0u,
                                 .array_offset = 0u,
                                 .count = 2u,
                                 .type = descriptor_type::texture_unordered_access_view,
                                 .descriptors = uavs.data(),
                             });
  commands->bind_pipeline(pipeline_stage::all_compute, state.ui_mask);
  const uint32_t show_mask_value = write_mask_view ? 1u : 0u;
  commands->push_constants(shader_stage::all_compute, state.ui_mask_layout, 2u, 0u, 1u, &show_mask_value);
  commands->dispatch((state.width + 7u) / 8u, (state.height + 7u) / 8u, 1u);
  commands->barrier(state.ui_alpha, resource_usage::unordered_access, resource_usage::shader_resource);
  if (write_mask_view) {
    commands->barrier(back_buffer, resource_usage::present, resource_usage::copy_dest);
    commands->barrier(state.mask_view, resource_usage::unordered_access, resource_usage::copy_source);
    commands->copy_resource(state.mask_view, back_buffer);
    commands->barrier(state.mask_view, resource_usage::copy_source, resource_usage::unordered_access);
    commands->barrier(back_buffer, resource_usage::copy_dest, resource_usage::present);
  } else {
    commands->barrier(state.ui_color_alpha, resource_usage::unordered_access, resource_usage::shader_resource);
  }
  queue->flush_immediate_command_list();
}

}  // namespace fate_extra::frame_generation
