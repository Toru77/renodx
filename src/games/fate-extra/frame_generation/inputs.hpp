#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <vector>

#include <embed/ui_extract.h>
#include <include/reshade.hpp>

#include "../../../utils/dlss/debug.hpp"
#include "../../../utils/log.hpp"
#include "../../../utils/state.hpp"
#include "../options.hpp"
#include "../upscaling/upscaling.hpp"

namespace fate_extra::frame_generation {

using namespace reshade::api;

struct State {
  std::shared_mutex mutex;
  swapchain* chain = nullptr;
  device* owner = nullptr;
  command_queue* queue = nullptr;
  std::vector<resource> back_buffers;
  resource scene_target = {};
  bool hudless_captured = false;
  uint32_t width = 0u;
  uint32_t height = 0u;
  format resource_format = format::unknown;
  resource hudless = {};
  resource_view hudless_srv = {};
  resource final_copy = {};
  resource_view final_copy_srv = {};
  resource ui_color_alpha = {};
  resource_view ui_color_alpha_srv = {};
  resource_view ui_color_alpha_uav = {};
  pipeline_layout layout = {};
  pipeline ui_extract = {};
  std::optional<renodx::utils::dlss::debug::TaggedResourceProviderHandle> debug_provider;

  void ReleaseTextures(device* dev) {
    if (dev != nullptr) {
      if (hudless_srv.handle) dev->destroy_resource_view(hudless_srv);
      if (final_copy_srv.handle) dev->destroy_resource_view(final_copy_srv);
      if (ui_color_alpha_srv.handle) dev->destroy_resource_view(ui_color_alpha_srv);
      if (ui_color_alpha_uav.handle) dev->destroy_resource_view(ui_color_alpha_uav);
      if (hudless.handle) dev->destroy_resource(hudless);
      if (final_copy.handle) dev->destroy_resource(final_copy);
      if (ui_color_alpha.handle) dev->destroy_resource(ui_color_alpha);
    }
    hudless = {};
    hudless_srv = {};
    final_copy = {};
    final_copy_srv = {};
    ui_color_alpha = {};
    ui_color_alpha_srv = {};
    ui_color_alpha_uav = {};
    width = 0u;
    height = 0u;
    resource_format = format::unknown;
  }

  void ReleaseAll(device* dev) {
    ReleaseTextures(dev);
    if (dev != nullptr) {
      if (ui_extract.handle) dev->destroy_pipeline(ui_extract);
      if (layout.handle) dev->destroy_pipeline_layout(layout);
    }
    ui_extract = {};
    layout = {};
    if (debug_provider) {
      renodx::utils::dlss::debug::UnregisterTaggedResourceProvider(*debug_provider);
      debug_provider.reset();
    }
    chain = nullptr;
    owner = nullptr;
    queue = nullptr;
    back_buffers.clear();
    scene_target = {};
    hudless_captured = false;
  }
};
inline State state;

inline bool EnsureResources(device* dev, resource back_buffer) {
  if (dev == nullptr || back_buffer.handle == 0u) return false;
  const auto desc = dev->get_resource_desc(back_buffer);
  const uint32_t width = desc.texture.width;
  const uint32_t height = desc.texture.height;
  const auto resource_format = desc.texture.format;
  if (state.hudless.handle == 0u || state.width != width || state.height != height
      || state.resource_format != resource_format) {
    state.ReleaseTextures(dev);
    const auto view_format = format_is_typeless(resource_format)
                                 ? format_to_default_typed(resource_format)
                                 : resource_format;
    if (!dev->create_resource(
            resource_desc(width, height, 1, 1, resource_format, 1, memory_heap::gpu_only,
                          resource_usage::copy_dest | resource_usage::shader_resource),
            nullptr, resource_usage::shader_resource, &state.hudless)
        || !dev->create_resource_view(state.hudless, resource_usage::shader_resource,
                                      resource_view_desc(view_format), &state.hudless_srv)
        || !dev->create_resource(
            resource_desc(width, height, 1, 1, resource_format, 1, memory_heap::gpu_only,
                          resource_usage::copy_dest | resource_usage::shader_resource),
            nullptr, resource_usage::shader_resource, &state.final_copy)
        || !dev->create_resource_view(state.final_copy, resource_usage::shader_resource,
                                      resource_view_desc(view_format), &state.final_copy_srv)
        || !dev->create_resource(
            resource_desc(width, height, 1, 1, resource_format, 1, memory_heap::gpu_only,
                          resource_usage::unordered_access | resource_usage::shader_resource),
            nullptr, resource_usage::shader_resource, &state.ui_color_alpha)
        || !dev->create_resource_view(state.ui_color_alpha, resource_usage::shader_resource,
                                      resource_view_desc(view_format), &state.ui_color_alpha_srv)
        || !dev->create_resource_view(state.ui_color_alpha, resource_usage::unordered_access,
                                      resource_view_desc(view_format), &state.ui_color_alpha_uav)) {
      renodx::utils::log::e("fate-extra frame generation: texture allocation failed.");
      state.ReleaseTextures(dev);
      return false;
    }
    state.width = width;
    state.height = height;
    state.resource_format = resource_format;
  }
  if (state.layout.handle == 0u) {
    const std::array<pipeline_layout_param, 2> params = {
        pipeline_layout_param(descriptor_range{
            .count = 2, .type = descriptor_type::texture_shader_resource_view}),
        pipeline_layout_param(descriptor_range{
            .count = 1, .type = descriptor_type::texture_unordered_access_view}),
    };
    if (!dev->create_pipeline_layout(static_cast<uint32_t>(params.size()), params.data(), &state.layout)) {
      renodx::utils::log::e("fate-extra frame generation: pipeline layout creation failed.");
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
      renodx::utils::log::e("fate-extra frame generation: pipeline creation failed.");
      return false;
    }
    state.debug_provider = renodx::utils::dlss::debug::RegisterTaggedResourceProvider(dev, "fate-extra-fg");
    if (!state.debug_provider) {
      renodx::utils::log::e("fate-extra frame generation: could not register tagged resource provider.");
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
  state.back_buffers.clear();
  const uint32_t count = swapchain->get_back_buffer_count();
  state.back_buffers.reserve(count);
  for (uint32_t i = 0u; i < count; ++i) {
    state.back_buffers.push_back(swapchain->get_back_buffer(i));
  }
  if (state.hudless.handle != 0u && !state.back_buffers.empty()) {
    const auto desc = dev->get_resource_desc(state.back_buffers.front());
    if (state.width != desc.texture.width || state.height != desc.texture.height
        || state.resource_format != desc.texture.format) {
      state.ReleaseTextures(dev);
    }
  }
  state.hudless_captured = false;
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
  const auto render_target = dev->get_resource_from_view(render_target_view);
  if (render_target.handle == 0u) return;
  const auto back_buffer = state.chain->get_current_back_buffer();
  if (back_buffer.handle == 0u) return;
  const auto render_target_desc = dev->get_resource_desc(render_target);
  const auto back_buffer_desc = dev->get_resource_desc(back_buffer);
  if (render_target_desc.texture.width != back_buffer_desc.texture.width
      || render_target_desc.texture.height != back_buffer_desc.texture.height) {
    return;
  }
  state.scene_target = render_target;
  if (state.hudless_captured) return;
  if (!EnsureResources(dev, render_target)) return;
  list->barrier(render_target, resource_usage::render_target, resource_usage::copy_source);
  list->barrier(state.hudless, resource_usage::shader_resource, resource_usage::copy_dest);
  list->copy_resource(render_target, state.hudless);
  list->barrier(state.hudless, resource_usage::copy_dest, resource_usage::shader_resource);
  list->barrier(render_target, resource_usage::copy_source, resource_usage::render_target);
  state.hudless_captured = true;
}

inline void OnPresent(command_queue* queue, swapchain* swapchain, const rect*, const rect*, uint32_t, const rect*) {
  if (options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) return;
  if (queue == nullptr || swapchain == nullptr) return;
  const std::unique_lock lock(state.mutex);
  auto* dev = queue->get_device();
  if (dev == nullptr || state.chain != swapchain || state.owner != dev) return;
  state.queue = queue;
  command_list* commands = queue->get_immediate_command_list();
  if (commands == nullptr) return;
  const auto back_buffer = swapchain->get_current_back_buffer();
  if (back_buffer.handle == 0u) return;
  const auto source = (state.scene_target.handle != 0u ? state.scene_target : back_buffer);
  if (!EnsureResources(dev, source)) return;

  commands->barrier(source, resource_usage::present, resource_usage::copy_source);
  if (!state.hudless_captured) {
    commands->barrier(state.hudless, resource_usage::shader_resource, resource_usage::copy_dest);
    commands->copy_resource(source, state.hudless);
    commands->barrier(state.hudless, resource_usage::copy_dest, resource_usage::shader_resource);
  }
  commands->barrier(state.final_copy, resource_usage::shader_resource, resource_usage::copy_dest);
  commands->copy_resource(source, state.final_copy);
  commands->barrier(state.final_copy, resource_usage::copy_dest, resource_usage::shader_resource);
  commands->barrier(source, resource_usage::copy_source, resource_usage::present);

  commands->barrier(state.ui_color_alpha, resource_usage::shader_resource, resource_usage::unordered_access);
  const std::array<resource_view, 2> srvs = {state.hudless_srv, state.final_copy_srv};
  commands->push_descriptors(shader_stage::all_compute, state.layout, 0u,
                             descriptor_table_update{
                                 .table = {},
                                 .binding = 0u,
                                 .array_offset = 0u,
                                 .count = 2u,
                                 .type = descriptor_type::texture_shader_resource_view,
                                 .descriptors = srvs.data(),
                             });
  const std::array<resource_view, 1> uavs = {state.ui_color_alpha_uav};
  commands->push_descriptors(shader_stage::all_compute, state.layout, 1u,
                             descriptor_table_update{
                                 .table = {},
                                 .binding = 0u,
                                 .array_offset = 0u,
                                 .count = 1u,
                                 .type = descriptor_type::texture_unordered_access_view,
                                 .descriptors = uavs.data(),
                             });
  commands->bind_pipeline(pipeline_stage::all_compute, state.ui_extract);
  commands->dispatch((state.width + 7u) / 8u, (state.height + 7u) / 8u, 1u);
  commands->barrier(state.ui_color_alpha, resource_usage::unordered_access, resource_usage::shader_resource);

  if (state.debug_provider) {
    const renodx::utils::dlss::debug::TaggedResource resources[] = {
        {.tag = renodx::utils::dlss::debug::Tag::OTHER,
         .resource = state.hudless,
         .frame_index = upscaling::frame_index,
         .name = "fg_hudless"},
        {.tag = renodx::utils::dlss::debug::Tag::OTHER,
         .resource = state.ui_color_alpha,
         .frame_index = upscaling::frame_index,
         .name = "fg_ui_color_alpha"},
    };
    if (!renodx::utils::dlss::debug::PublishTaggedResources(*state.debug_provider, resources)) {
      renodx::utils::log::e("fate-extra frame generation: could not publish tagged resources.");
    }
  }

  state.scene_target = {};
  state.hudless_captured = false;
}

}  // namespace fate_extra::frame_generation
