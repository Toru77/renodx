#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>

#include <embed/upscaling_inputs.h>
#include <include/reshade.hpp>

#include "../../../utils/dlss/debug.hpp"
#include "../../../utils/log.hpp"
#include "../../../utils/state.hpp"
#include "../options.hpp"

namespace fate_extra::upscaling {

using namespace reshade::api;

inline std::shared_mutex mutex;
inline device* capture_device = nullptr;
inline bool observed_frame = false;
inline uint64_t frame_index = 0u;

struct FrameInputs {
  resource color = {};
  resource output = {};
  resource_view output_uav = {};
  uint32_t render_width = 0u;
  uint32_t render_height = 0u;
  uint32_t output_width = 0u;
  uint32_t output_height = 0u;
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float pre_exposure = 1.f;
  bool camera_cut = false;
};
inline std::optional<FrameInputs> frame_inputs;

struct FrameBindings {
  descriptor_table inputs = {};
  uint64_t retire = 0u;
};

struct Recording {
  device* owner = nullptr;
  pipeline_layout layout = {};
  pipeline prepare = {};
  resource motion = {}, scene_depth = {};
  resource_view motion_uav = {}, depth_uav = {};
  uint32_t width = 0, height = 0;
  std::array<FrameBindings, 3> bindings = {};
  fence completion = {};
  uint64_t submitted = 0;
  command_list* pending = nullptr;
  command_queue* executing_queue = nullptr;
  bool failed = false;
  std::optional<renodx::utils::dlss::debug::TaggedResourceProviderHandle> debug_provider;

  void ReleaseTextures() {
    for (auto* view : {&motion_uav, &depth_uav}) {
      if (view->handle) owner->destroy_resource_view(*view);
      *view = {};
    }
    for (auto* texture : {&motion, &scene_depth}) {
      if (texture->handle) owner->destroy_resource(*texture);
      *texture = {};
    }
  }
};
inline std::unique_ptr<Recording> recording;

inline void Destroy(device* source) {
  std::unique_lock lock(mutex);
  if (source && capture_device != source) return;
  capture_device = nullptr;
  frame_inputs.reset();
  observed_frame = false;
  auto retiring = std::move(recording);
  lock.unlock();
  if (!retiring) return;
  auto& state = *retiring;
  auto* dev = state.owner;
  if (state.executing_queue) state.executing_queue->wait_idle();
  if (state.submitted && (!dev->wait(state.completion, state.submitted) || dev->get_completed_fence_value(state.completion) == UINT64_MAX)) {
    renodx::utils::log::e("fate-extra upscaling: final GPU wait failed.");
  }
  if (state.debug_provider) {
    renodx::utils::dlss::debug::UnregisterTaggedResourceProvider(*state.debug_provider);
  }
  for (const auto& slot : state.bindings) {
    if (slot.inputs.handle) dev->free_descriptor_table(slot.inputs);
  }
  state.ReleaseTextures();
  if (state.prepare.handle) dev->destroy_pipeline(state.prepare);
  if (state.layout.handle) dev->destroy_pipeline_layout(state.layout);
  if (state.completion.handle) dev->destroy_fence(state.completion);
}

inline void OnDestroyQueue(command_queue* queue) {
  std::unique_lock lock(mutex);
  if (!recording || recording->executing_queue != queue) return;
  // The last scene may be submitted without another Present to signal its fence.
  recording->executing_queue = nullptr;
  recording->failed = true;
  lock.unlock();
  queue->wait_idle();
}

inline void OnExecute(command_queue* queue, command_list* list) {
  const std::scoped_lock lock(mutex);
  if (recording && recording->pending == list) recording->executing_queue = queue;
}

inline void OnPresent(command_queue* queue, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  const std::scoped_lock lock(mutex);
  if (capture_device != queue->get_device()) return;
  frame_inputs.reset();
  observed_frame = false;
  ++frame_index;
  if (!recording) return;
  auto& state = *recording;
  if (!state.pending || state.failed) return;
  if (state.executing_queue != queue || !queue->signal(state.completion, state.submitted + 1)) {
    renodx::utils::log::e("fate-extra upscaling: could not retire scene commands on the presentation queue.");
    state.failed = true;
    return;
  }
  state.bindings[state.submitted % state.bindings.size()].retire = state.submitted + 1;
  ++state.submitted;
  state.pending = nullptr;
  state.executing_queue = nullptr;
}

template <size_t N>
inline bool ReadRows(device* dev, const buffer_range& range, const uint32_t (&indexes)[N], std::array<std::array<float, 4>, N>* rows) {
  constexpr auto stride = sizeof(std::array<float, 4>);
  const auto length = (*std::ranges::max_element(indexes) + 1) * stride;
  if (!range.buffer.handle || range.size < length) return false;
  const auto size = dev->get_resource_desc(range.buffer).buffer.size;
  if (range.offset > size || size - range.offset < length) return false;
  void* bytes = nullptr;
  if (!dev->map_buffer_region(range.buffer, range.offset, length, map_access::read_only, &bytes)) return false;
  for (size_t i = 0; i < N; ++i) {
    std::memcpy((*rows)[i].data(), static_cast<const uint8_t*>(bytes) + indexes[i] * stride, stride);
  }
  dev->unmap_buffer_region(range.buffer);
  return true;
}

inline void OnTaauDispatched(command_list* list) {
  auto* dev = list->get_device();
  if (options::upscaler == static_cast<float>(options::Upscaler::TAAU) || dev->get_api() != device_api::d3d12) return;
  const std::scoped_lock lock(mutex);
  if ((capture_device != nullptr && capture_device != dev) || observed_frame
      || (recording && (recording->pending || recording->failed))) return;
  capture_device = dev;
  const auto snapshot = renodx::utils::state::GetSnapshot(list);
  const auto taau_range = renodx::utils::state::CopyBoundConstantBuffer(list, shader_stage::compute, 0);
  const auto view_range = renodx::utils::state::CopyBoundConstantBuffer(list, shader_stage::compute, 1);
  std::array<std::array<float, 4>, 4> taau_rows;
  std::array<std::array<float, 4>, 1> view_rows;
  if (!snapshot || !taau_range || !view_range
      || !ReadRows(dev, *taau_range, {0, 26, 27, 28}, &taau_rows)
      || !ReadRows(dev, *view_range, {139}, &view_rows)) return;
  const auto color_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 1);
  const auto depth_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 2);
  const auto velocity_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 3);
  const auto output_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::unordered_access_view, 0);
  if (!color_view.handle || !depth_view.handle || !velocity_view.handle || !output_view.handle) return;
  const auto color = dev->get_resource_from_view(color_view);
  const auto output = dev->get_resource_from_view(output_view);
  const auto& view_min = taau_rows[1];
  const auto& view_size = taau_rows[2];
  const auto& jitter = taau_rows[3];
  if (view_min[0] != 0.f || view_min[1] != 0.f) {
    static bool logged = false;
    if (!logged) {
      logged = true;
      renodx::utils::log::w("fate-extra upscaling: TAAU view min (", view_min[0], ", ", view_min[1], ") is not supported.");
    }
    return;
  }
  const auto render_width = static_cast<uint32_t>(std::lround(view_size[0]));
  const auto render_height = static_cast<uint32_t>(std::lround(view_size[1]));
  if (render_width == 0u || render_height == 0u) return;
  const auto output_desc = dev->get_resource_desc(output);
  const auto output_width = output_desc.texture.width;
  const auto output_height = output_desc.texture.height;
  const bool camera_cut = std::bit_cast<uint32_t>(taau_rows[0][2]) != 0u;
  float pre_exposure = view_rows[0][2];
  if (!std::isfinite(pre_exposure) || pre_exposure <= 0.f) {
    pre_exposure = 1.f;
  }

  observed_frame = true;
  if (!recording) {
    recording = std::make_unique<Recording>();
    auto& state = *recording;
    state.owner = dev;
    state.failed = true;
    const descriptor_range ranges[] = {
        {.count = 2, .type = descriptor_type::texture_shader_resource_view},
        {.binding = 2, .count = 2, .type = descriptor_type::texture_unordered_access_view},
        {.binding = 4, .count = 1, .type = descriptor_type::constant_buffer},
        {.binding = 5, .dx_register_index = 1, .count = 1, .type = descriptor_type::constant_buffer}};
    const pipeline_layout_param param(1, ranges);
    const auto create = [&](std::span<const uint8_t> code, pipeline* out) {
      shader_desc shader = {.code = code.data(), .code_size = code.size()};
      const pipeline_subobject object = {pipeline_subobject_type::compute_shader, 1, &shader};
      return dev->create_pipeline(state.layout, 1, &object, out);
    };
    if (!dev->create_fence(0, fence_flags::none, &state.completion) || !dev->create_pipeline_layout(1, &param, &state.layout)
        || !create(__upscaling_inputs, &state.prepare)) {
      renodx::utils::log::e("fate-extra upscaling: compute setup failed.");
      return;
    }
    for (auto& slot : state.bindings) {
      if (!dev->allocate_descriptor_table(state.layout, 0, &slot.inputs)) {
        renodx::utils::log::e("fate-extra upscaling: descriptor allocation failed.");
        return;
      }
    }
    state.debug_provider = renodx::utils::dlss::debug::RegisterTaggedResourceProvider(dev, "fate-extra");
    state.failed = false;
  }
  auto& state = *recording;
  auto& slot = state.bindings[state.submitted % state.bindings.size()];
  const bool resize = render_width != state.width || render_height != state.height;
  const auto retire = (resize ? state.submitted : slot.retire);
  if (retire && (!dev->wait(state.completion, retire) || dev->get_completed_fence_value(state.completion) == UINT64_MAX)) {
    renodx::utils::log::e("fate-extra upscaling: GPU retirement failed.");
    state.failed = true;
    return;
  }
  constexpr auto write = resource_usage::unordered_access;
  constexpr auto read = resource_usage::shader_resource_non_pixel;
  if (resize) {
    state.ReleaseTextures();
    const auto texture = [&](format fmt, resource* out, resource_view* binding) {
      const resource_desc spec(render_width, render_height, 1, 1, fmt, 1, memory_heap::gpu_only, write | resource_usage::shader_resource);
      return dev->create_resource(spec, nullptr, write, out)
          && dev->create_resource_view(*out, write, resource_view_desc(fmt), binding);
    };
    if (!texture(format::r16g16_float, &state.motion, &state.motion_uav)
        || !texture(format::r32_float, &state.scene_depth, &state.depth_uav)) {
      renodx::utils::log::e("fate-extra upscaling: texture allocation failed.");
      state.failed = true;
      return;
    }
    state.width = render_width;
    state.height = render_height;
  }
  const buffer_range taau_constants{taau_range->buffer, taau_range->offset, 512};
  const buffer_range view_constants{view_range->buffer, view_range->offset, 2560};
  const auto taau_buffer_size = dev->get_resource_desc(taau_range->buffer).buffer.size;
  const auto view_buffer_size = dev->get_resource_desc(view_range->buffer).buffer.size;
  if (taau_buffer_size < taau_constants.offset + taau_constants.size
      || view_buffer_size < view_constants.offset + view_constants.size) {
    renodx::utils::log::e("fate-extra upscaling: constant buffers are smaller than the required binding sizes.");
    return;
  }
  const resource_view inputs[] = {depth_view, velocity_view};
  dev->update_descriptors({.table = slot.inputs, .count = 2, .type = descriptor_type::texture_shader_resource_view, .descriptors = inputs});
  const resource_view outputs[] = {state.motion_uav, state.depth_uav};
  dev->update_descriptors({.table = slot.inputs, .binding = 2, .count = 2, .type = descriptor_type::texture_unordered_access_view, .descriptors = outputs});
  dev->update_descriptors({.table = slot.inputs, .binding = 4, .count = 1, .type = descriptor_type::constant_buffer, .descriptors = &taau_constants});
  dev->update_descriptors({.table = slot.inputs, .binding = 5, .count = 1, .type = descriptor_type::constant_buffer, .descriptors = &view_constants});
  state.pending = list;
  list->bind_pipeline(pipeline_stage::all_compute, state.prepare);
  list->bind_descriptor_tables(shader_stage::compute, state.layout, 0, 1, &slot.inputs);
  list->dispatch((render_width + 7) / 8, (render_height + 7) / 8, 1);
  list->barrier(state.motion, write, read);
  list->barrier(state.scene_depth, write, read);
  frame_inputs = FrameInputs{
      .color = color,
      .output = output,
      .output_uav = output_view,
      .render_width = render_width,
      .render_height = render_height,
      .output_width = output_width,
      .output_height = output_height,
      .jitter_x = jitter[0],
      .jitter_y = jitter[1],
      .pre_exposure = pre_exposure,
      .camera_cut = camera_cut,
  };
  if (state.debug_provider) {
    const renodx::utils::dlss::debug::TaggedResource resources[] = {
        {.tag = renodx::utils::dlss::debug::Tag::DEPTH, .resource = state.scene_depth, .frame_index = frame_index, .name = "scene_depth"},
        {.tag = renodx::utils::dlss::debug::Tag::MOTION_VECTORS, .resource = state.motion, .frame_index = frame_index, .name = "motion_pixels"},
        {.tag = renodx::utils::dlss::debug::Tag::INPUT_COLOR, .resource = color, .frame_index = frame_index, .name = "taau_input_color"},
    };
    if (!renodx::utils::dlss::debug::PublishTaggedResources(*state.debug_provider, resources)) {
      renodx::utils::log::e("fate-extra upscaling: could not publish tagged resources.");
    }
  }
  list->barrier(state.motion, read, write);
  list->barrier(state.scene_depth, read, write);
  snapshot->Apply();
}

}  // namespace fate_extra::upscaling
