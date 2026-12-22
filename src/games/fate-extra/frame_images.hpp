#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>

#include <embed/frame_image.h>
#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/log.hpp"

namespace fate_extra::frame_images {

using namespace reshade::api;

inline constexpr uint32_t PICTURE_WIDTH = 480u;
inline constexpr uint32_t PICTURE_HEIGHT = 272u;
inline constexpr uint32_t PICTURE_ROW_PITCH = (PICTURE_WIDTH * 4u + 255u) & ~255u;
inline constexpr uint32_t PICTURE_DELAY = 8u;
inline constexpr uint32_t RING_SIZE = 9u;

inline thread_local bool recording_commands = false;

struct RingSlot {
  resource readback = {};
  uint64_t present = UINT64_MAX;
  bool has_picture = false;
};

struct State {
  std::mutex mutex;
  device* owner = nullptr;
  swapchain* chain = nullptr;
  command_queue* queue = nullptr;
  uint32_t width = 0u;
  uint32_t height = 0u;
  format source_format = format::unknown;
  uint64_t present_counter = 0u;
  resource capture = {};
  resource_view capture_srv = {};
  resource output = {};
  resource_view output_uav = {};
  pipeline_layout layout = {};
  pipeline picture_pipeline = {};
  std::array<RingSlot, RING_SIZE> ring = {};
  std::array<uint8_t, PICTURE_WIDTH * PICTURE_HEIGHT * 4u> pixels = {};

  void ReleaseAll(device* dev) {
    if (dev != nullptr) {
      if (capture_srv.handle != 0u) dev->destroy_resource_view(capture_srv);
      if (output_uav.handle != 0u) dev->destroy_resource_view(output_uav);
      if (capture.handle != 0u) dev->destroy_resource(capture);
      if (output.handle != 0u) dev->destroy_resource(output);
      for (auto& slot : ring) {
        if (slot.readback.handle != 0u) dev->destroy_resource(slot.readback);
        slot.readback = {};
        slot.present = UINT64_MAX;
        slot.has_picture = false;
      }
      if (picture_pipeline.handle != 0u) dev->destroy_pipeline(picture_pipeline);
      if (layout.handle != 0u) dev->destroy_pipeline_layout(layout);
    }
    capture = {};
    capture_srv = {};
    output = {};
    output_uav = {};
    layout = {};
    picture_pipeline = {};
    for (auto& slot : ring) {
      slot = {};
    }
    width = 0u;
    height = 0u;
    source_format = format::unknown;
    present_counter = 0u;
    owner = nullptr;
    chain = nullptr;
    queue = nullptr;
  }
};
inline State state;

struct ScopedRecording {
  ScopedRecording() { recording_commands = true; }
  ~ScopedRecording() { recording_commands = false; }
  ScopedRecording(const ScopedRecording&) = delete;
  ScopedRecording& operator=(const ScopedRecording&) = delete;
};

inline void OnPresent(command_queue* queue, swapchain* swapchain) {
  const std::unique_lock lock(state.mutex);
  if (!TracyIsConnected) {
    if (state.owner != nullptr || state.capture.handle != 0u) {
      if (state.queue != nullptr) state.queue->wait_idle();
      state.ReleaseAll(state.owner);
    }
    return;
  }
  if (queue == nullptr || swapchain == nullptr) {
    ++state.present_counter;
    return;
  }
  auto* const dev = queue->get_device();
  if (dev == nullptr) {
    ++state.present_counter;
    return;
  }
  if ((state.owner != nullptr && state.owner != dev)
      || (state.chain != nullptr && state.chain != swapchain)) {
    if (state.queue != nullptr) state.queue->wait_idle();
    state.ReleaseAll(state.owner);
  }
  state.owner = dev;
  state.chain = swapchain;
  state.queue = queue;

  const auto back_buffer = swapchain->get_current_back_buffer();
  const auto back_buffer_desc =
      back_buffer.handle != 0u ? dev->get_resource_desc(back_buffer) : resource_desc();
  const uint32_t width = back_buffer_desc.texture.width;
  const uint32_t height = back_buffer_desc.texture.height;
  const auto source_format = back_buffer_desc.texture.format;
  const bool has_back_buffer = back_buffer.handle != 0u && width != 0u && height != 0u;
  if (has_back_buffer && state.capture.handle != 0u
      && (state.width != width || state.height != height
          || state.source_format != source_format)) {
    if (state.queue != nullptr) state.queue->wait_idle();
    state.ReleaseAll(dev);
    state.owner = dev;
    state.chain = swapchain;
    state.queue = queue;
  }

  if (has_back_buffer && state.capture.handle == 0u) {
    const ScopedRecording creation_recording;
    const auto view_format = format_is_typeless(source_format)
                                 ? format_to_default_typed(source_format)
                                 : source_format;
    std::array<pipeline_layout_param, 3> params = {
        pipeline_layout_param(descriptor_range{
            .count = 1, .type = descriptor_type::texture_shader_resource_view}),
        pipeline_layout_param(descriptor_range{
            .count = 1, .type = descriptor_type::texture_unordered_access_view}),
        pipeline_layout_param(constant_range{
            .count = 1, .visibility = shader_stage::all_compute}),
    };
    bool created = dev->create_resource(
                       resource_desc(width, height, 1, 1, source_format, 1, memory_heap::gpu_only,
                                     resource_usage::copy_dest | resource_usage::shader_resource),
                       nullptr, resource_usage::shader_resource, &state.capture)
                   && dev->create_resource_view(state.capture, resource_usage::shader_resource,
                                                resource_view_desc(view_format), &state.capture_srv)
                   && dev->create_resource(
                       resource_desc(PICTURE_WIDTH, PICTURE_HEIGHT, 1, 1, format::r8g8b8a8_unorm, 1,
                                     memory_heap::gpu_only,
                                     resource_usage::unordered_access | resource_usage::copy_source),
                       nullptr, resource_usage::unordered_access, &state.output)
                   && dev->create_resource_view(state.output, resource_usage::unordered_access,
                                                resource_view_desc(format::r8g8b8a8_unorm),
                                                &state.output_uav)
                   && dev->create_pipeline_layout(static_cast<uint32_t>(params.size()),
                                                  params.data(), &state.layout);
    if (created) {
      shader_desc shader = {.code = __frame_image.data(), .code_size = __frame_image.size()};
      const pipeline_subobject subobject = {
          .type = pipeline_subobject_type::compute_shader,
          .count = 1,
          .data = &shader,
      };
      created = dev->create_pipeline(state.layout, 1, &subobject, &state.picture_pipeline);
    }
    if (created) {
      for (auto& ring_slot : state.ring) {
        created = created
                  && dev->create_resource(
                      resource_desc(static_cast<uint64_t>(PICTURE_ROW_PITCH) * PICTURE_HEIGHT,
                                    memory_heap::gpu_to_cpu, resource_usage::copy_dest),
                      nullptr, resource_usage::copy_dest, &ring_slot.readback);
        ring_slot.has_picture = false;
        ring_slot.present = UINT64_MAX;
      }
    }
    if (!created) {
      static bool logged_allocation_failure = false;
      if (!logged_allocation_failure) {
        logged_allocation_failure = true;
        renodx::utils::log::e("fate-extra frame images: resource creation failed.");
      }
      state.ReleaseAll(dev);
      state.owner = dev;
      state.chain = swapchain;
      state.queue = queue;
    } else {
      state.width = width;
      state.height = height;
      state.source_format = source_format;
    }
  }

  const uint64_t present = state.present_counter++;
  if (present >= PICTURE_DELAY) {
    auto& old_slot = state.ring[(present - PICTURE_DELAY) % RING_SIZE];
    if (old_slot.has_picture && old_slot.present + PICTURE_DELAY == present
        && old_slot.readback.handle != 0u) {
      void* mapped = nullptr;
      if (dev->map_buffer_region(old_slot.readback, 0u,
                                 static_cast<uint64_t>(PICTURE_ROW_PITCH) * PICTURE_HEIGHT,
                                 map_access::read_only, &mapped)
          && mapped != nullptr) {
        for (uint32_t y = 0u; y < PICTURE_HEIGHT; ++y) {
          std::memcpy(state.pixels.data() + static_cast<size_t>(y) * PICTURE_WIDTH * 4u,
                      static_cast<const uint8_t*>(mapped) + static_cast<size_t>(y) * PICTURE_ROW_PITCH,
                      PICTURE_WIDTH * 4u);
        }
        dev->unmap_buffer_region(old_slot.readback);
        FrameImage(state.pixels.data(), PICTURE_WIDTH, PICTURE_HEIGHT, PICTURE_DELAY, false);
      }
    }
    old_slot.has_picture = false;
  }

  auto& slot = state.ring[present % RING_SIZE];
  slot.has_picture = false;
  slot.present = present;
  if (!has_back_buffer || state.capture.handle == 0u || slot.readback.handle == 0u) return;
  command_list* commands = queue->get_immediate_command_list();
  if (commands == nullptr) return;

  const ScopedRecording recording;
  commands->barrier(back_buffer, resource_usage::present, resource_usage::copy_source);
  commands->barrier(state.capture, resource_usage::shader_resource, resource_usage::copy_dest);
  commands->copy_resource(back_buffer, state.capture);
  commands->barrier(state.capture, resource_usage::copy_dest, resource_usage::shader_resource);
  commands->barrier(back_buffer, resource_usage::copy_source, resource_usage::present);

  const std::array<resource_view, 1> srvs = {state.capture_srv};
  commands->push_descriptors(shader_stage::all_compute, state.layout, 0u,
                             descriptor_table_update{
                                 .table = {},
                                 .binding = 0u,
                                 .array_offset = 0u,
                                 .count = 1u,
                                 .type = descriptor_type::texture_shader_resource_view,
                                 .descriptors = srvs.data(),
                             });
  const std::array<resource_view, 1> uavs = {state.output_uav};
  commands->push_descriptors(shader_stage::all_compute, state.layout, 1u,
                             descriptor_table_update{
                                 .table = {},
                                 .binding = 0u,
                                 .array_offset = 0u,
                                 .count = 1u,
                                 .type = descriptor_type::texture_unordered_access_view,
                                 .descriptors = uavs.data(),
                             });
  commands->bind_pipeline(pipeline_stage::all_compute, state.picture_pipeline);
  uint32_t color_space_mode = 0u;
  switch (swapchain->get_color_space()) {
    case color_space::extended_srgb_linear:
      color_space_mode = 1u;
      break;
    case color_space::hdr10_st2084:
      color_space_mode = 2u;
      break;
    default:
      color_space_mode = 0u;
      break;
  }
  commands->push_constants(shader_stage::all_compute, state.layout, 2u, 0u, 1u, &color_space_mode);
  commands->dispatch((PICTURE_WIDTH + 7u) / 8u, (PICTURE_HEIGHT + 7u) / 8u, 1u);
  commands->barrier(state.output, resource_usage::unordered_access, resource_usage::copy_source);
  commands->copy_texture_to_buffer(state.output, 0u, nullptr, slot.readback, 0u,
                                   PICTURE_WIDTH, PICTURE_HEIGHT);
  commands->barrier(state.output, resource_usage::copy_source, resource_usage::unordered_access);
  queue->flush_immediate_command_list();
  slot.has_picture = true;
}

inline void OnDestroySwapchain(swapchain* swapchain, bool /*resize*/) {
  const std::unique_lock lock(state.mutex);
  if (state.chain != swapchain && swapchain != nullptr) return;
  if (state.queue != nullptr) state.queue->wait_idle();
  state.ReleaseAll(state.owner);
}

inline void OnDestroyDevice(device* dev) {
  const std::unique_lock lock(state.mutex);
  if (state.owner == nullptr || (dev != nullptr && state.owner != dev)) return;
  if (state.queue != nullptr) state.queue->wait_idle();
  state.ReleaseAll(state.owner);
}

}  // namespace fate_extra::frame_images

#endif
