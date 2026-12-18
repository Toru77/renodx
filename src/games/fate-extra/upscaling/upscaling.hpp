#pragma once

#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>

#include <embed/upscaling_box.h>
#include <embed/upscaling_compose.h>
#include <embed/upscaling_inputs.h>
#include <include/reshade.hpp>

#include "../../../utils/dlss/temporal.hpp"
#include "../../../utils/log.hpp"
#include "../../../utils/state.hpp"
#include "../options.hpp"
#include "../streamline.hpp"
#include "./fsr.hpp"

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
  resource depth = {};
  resource motion = {};
  uint32_t render_width = 0u;
  uint32_t render_height = 0u;
  uint32_t output_width = 0u;
  uint32_t output_height = 0u;
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float pre_exposure = 1.f;
  float camera_near = 10.f;
  float camera_fov_vertical = 1.0472f;
  bool camera_cut = false;
  renodx::utils::dlss::temporal::FrameState camera = {};
};
inline std::optional<FrameInputs> frame_inputs;

struct FrameBindings {
  descriptor_table inputs = {};
  descriptor_table compose = {};
  descriptor_table box = {};
  resource_view output_uav = {};
  uint64_t retire = 0u;
};

struct GhostingParameters {
  uint32_t marked_enabled = 0u;
  uint32_t lost_motion_enabled = 0u;
  uint32_t history_valid = 0u;
  float strength = 0.f;
};

struct ComposeParameters {
  uint32_t show_mask = 0u;
  uint32_t clamp_enabled = 0u;
  float strength = 0.f;
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float stability = 0.f;
};

struct BoxParameters {
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float stability = 0.f;
  uint32_t history_valid = 0u;
};

struct Recording {
  device* owner = nullptr;
  pipeline_layout layout = {};
  pipeline_layout compose_layout = {};
  pipeline_layout box_layout = {};
  pipeline prepare = {};
  pipeline compose = {};
  pipeline box = {};
  resource motion = {}, scene_depth = {}, upscaled = {};
  resource mask = {};
  std::array<resource, 2> classes = {};
  std::array<resource, 2> box_min = {}, box_max = {};
  resource_view motion_uav = {}, depth_uav = {}, upscaled_uav = {}, upscaled_srv = {};
  resource_view motion_srv = {}, depth_srv = {};
  resource_view mask_uav = {};
  std::array<resource_view, 2> classes_uav = {};
  std::array<resource_view, 2> classes_srv = {};
  std::array<resource_view, 2> box_min_uav = {}, box_max_uav = {};
  std::array<resource_view, 2> box_min_srv = {}, box_max_srv = {};
  uint32_t width = 0, height = 0;
  uint32_t output_width = 0, output_height = 0;
  uint64_t last_upscaled_frame = UINT64_MAX;
  uint64_t last_box_frame = UINT64_MAX;
  uint64_t last_observed_frame = UINT64_MAX;
  uint32_t class_index = 0u;
  std::array<FrameBindings, 3> bindings = {};
  fence completion = {};
  uint64_t submitted = 0;
  command_list* pending = nullptr;
  command_queue* executing_queue = nullptr;
  bool failed = false;

  void ReleaseTextures() {
    for (auto& slot : bindings) {
      if (slot.output_uav.handle) owner->destroy_resource_view(slot.output_uav);
      slot.output_uav = {};
    }
    if (mask_uav.handle) owner->destroy_resource_view(mask_uav);
    mask_uav = {};
    for (auto& view : classes_uav) {
      if (view.handle) owner->destroy_resource_view(view);
      view = {};
    }
    for (auto& view : classes_srv) {
      if (view.handle) owner->destroy_resource_view(view);
      view = {};
    }
    for (auto& view : box_min_uav) {
      if (view.handle) owner->destroy_resource_view(view);
      view = {};
    }
    for (auto& view : box_max_uav) {
      if (view.handle) owner->destroy_resource_view(view);
      view = {};
    }
    for (auto& view : box_min_srv) {
      if (view.handle) owner->destroy_resource_view(view);
      view = {};
    }
    for (auto& view : box_max_srv) {
      if (view.handle) owner->destroy_resource_view(view);
      view = {};
    }
    for (auto* view : {&motion_uav, &depth_uav, &upscaled_uav, &upscaled_srv, &motion_srv, &depth_srv}) {
      if (view->handle) owner->destroy_resource_view(*view);
      *view = {};
    }
    for (auto* texture : {&motion, &scene_depth, &mask, &upscaled}) {
      if (texture->handle) owner->destroy_resource(*texture);
      *texture = {};
    }
    for (auto& texture : classes) {
      if (texture.handle) owner->destroy_resource(texture);
      texture = {};
    }
    for (auto& texture : box_min) {
      if (texture.handle) owner->destroy_resource(texture);
      texture = {};
    }
    for (auto& texture : box_max) {
      if (texture.handle) owner->destroy_resource(texture);
      texture = {};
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
  fsr::DestroyContext();
  for (const auto& slot : state.bindings) {
    if (slot.inputs.handle) dev->free_descriptor_table(slot.inputs);
    if (slot.compose.handle) dev->free_descriptor_table(slot.compose);
    if (slot.box.handle) dev->free_descriptor_table(slot.box);
  }
  state.ReleaseTextures();
  if (state.prepare.handle) dev->destroy_pipeline(state.prepare);
  if (state.compose.handle) dev->destroy_pipeline(state.compose);
  if (state.box.handle) dev->destroy_pipeline(state.box);
  if (state.layout.handle) dev->destroy_pipeline_layout(state.layout);
  if (state.compose_layout.handle) dev->destroy_pipeline_layout(state.compose_layout);
  if (state.box_layout.handle) dev->destroy_pipeline_layout(state.box_layout);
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
  if (options::upscaler == static_cast<float>(options::Upscaler::TAAU)
      && options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) {
    return;
  }
  const auto log_once = [](bool* logged, const char* message) {
    if (*logged) return;
    *logged = true;
    renodx::utils::log::w("fate-extra upscaling: ", message);
  };
  if (dev->get_api() != device_api::d3d12) {
    static bool logged_non_d3d12 = false;
    log_once(&logged_non_d3d12, "device is not D3D12.");
    return;
  }
  const std::scoped_lock lock(mutex);
  if ((capture_device != nullptr && capture_device != dev) || observed_frame
      || (recording && (recording->pending || recording->failed))) {
    if (recording && recording->failed) {
      static bool logged_failed = false;
      log_once(&logged_failed, "recording failed earlier; upscaling disabled.");
    }
    return;
  }
  capture_device = dev;
  const auto snapshot = renodx::utils::state::GetSnapshot(list);
  const auto taau_range = renodx::utils::state::CopyBoundConstantBuffer(list, shader_stage::compute, 0);
  const auto view_range = renodx::utils::state::CopyBoundConstantBuffer(list, shader_stage::compute, 1);
  std::array<std::array<float, 4>, 5> taau_rows;
  std::array<std::array<float, 4>, 17> view_rows;
  if (!snapshot || !taau_range || !view_range
      || !ReadRows(dev, *taau_range, {0, 24, 26, 27, 28}, &taau_rows)
      || !ReadRows(dev, *view_range, {20, 21, 22, 32, 33, 34, 35, 40, 41, 42, 43, 71, 126, 127, 128, 129, 139},
                   &view_rows)) {
    static bool logged_constants = false;
    log_once(&logged_constants, "TAAU constants or command list snapshot unavailable.");
    return;
  }
  const auto color_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 1);
  const auto depth_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 2);
  const auto velocity_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 3);
  const auto stencil_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 4);
  const auto output_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::unordered_access_view, 0);
  if (!color_view.handle || !depth_view.handle || !velocity_view.handle || !stencil_view.handle || !output_view.handle) {
    static bool logged_views = false;
    log_once(&logged_views, "TAAU input/output views unavailable.");
    return;
  }
  const auto color = dev->get_resource_from_view(color_view);
  const auto output = dev->get_resource_from_view(output_view);
  const auto& output_rect = taau_rows[1];
  const auto& view_min = taau_rows[2];
  const auto& view_size = taau_rows[3];
  const auto& jitter = taau_rows[4];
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
  const bool output_rect_valid = std::ranges::all_of(output_rect, [](float value) { return std::isfinite(value); })
      && output_rect[0] == 0.f && output_rect[1] == 0.f
      && output_rect[2] - output_rect[0] >= 1.f
      && output_rect[3] - output_rect[1] >= 1.f
      && output_rect[2] <= static_cast<float>(output_desc.texture.width)
      && output_rect[3] <= static_cast<float>(output_desc.texture.height);
  if (!output_rect_valid) {
    static bool logged_output_rect = false;
    if (!logged_output_rect) {
      logged_output_rect = true;
      renodx::utils::log::w("fate-extra upscaling: TAAU output rectangle (", output_rect[0], ", ", output_rect[1], ", ",
                            output_rect[2], ", ", output_rect[3], ") for ", output_desc.texture.width, "x",
                            output_desc.texture.height, " is not supported.");
    }
    return;
  }
  const auto output_width = static_cast<uint32_t>(std::lround(output_rect[2] - output_rect[0]));
  const auto output_height = static_cast<uint32_t>(std::lround(output_rect[3] - output_rect[1]));
  const bool camera_cut = std::bit_cast<uint32_t>(taau_rows[0][2]) != 0u;
  float pre_exposure = view_rows[16][1];
  if (!std::isfinite(pre_exposure) || pre_exposure <= 0.f) {
    pre_exposure = 1.f;
  }
  float camera_fov_vertical = 2.f * std::atan(1.f / view_rows[4][1]);
  if (!std::isfinite(camera_fov_vertical) || camera_fov_vertical < 0.1f || camera_fov_vertical > 3.0f) {
    camera_fov_vertical = 1.0472f;
  }
  float camera_near = view_rows[6][2];
  if (!std::isfinite(camera_near) || camera_near <= 0.01f || camera_near >= 10000.f) {
    camera_near = 10.f;
  }

  renodx::utils::dlss::temporal::FrameState camera = {};
  camera.frame_index = frame_index;
  camera.render_width = render_width;
  camera.render_height = render_height;
  for (size_t row = 0; row < 4; ++row) {
    std::copy(view_rows[3 + row].begin(), view_rows[3 + row].end(), camera.camera_view_to_clip.begin() + row * 4);
    std::copy(view_rows[7 + row].begin(), view_rows[7 + row].end(), camera.clip_to_camera_view.begin() + row * 4);
    std::copy(view_rows[12 + row].begin(), view_rows[12 + row].end(), camera.clip_to_prev_clip.begin() + row * 4);
  }
  const bool copied_values_finite = std::ranges::all_of(view_rows.begin(), view_rows.begin() + 16, [](const auto& row) {
    return std::ranges::all_of(row, [](float value) { return std::isfinite(value); });
  });
  DirectX::XMFLOAT4X4 clip_to_prev_clip_matrix = {};
  std::memcpy(clip_to_prev_clip_matrix.m, camera.clip_to_prev_clip.data(), sizeof(camera.clip_to_prev_clip));
  DirectX::XMVECTOR determinant = {};
  const auto inverse = DirectX::XMMatrixInverse(&determinant, DirectX::XMLoadFloat4x4(&clip_to_prev_clip_matrix));
  const float determinant_value = DirectX::XMVectorGetX(determinant);
  const bool camera_values_valid = copied_values_finite && view_rows[4][1] > 0.f;
  const bool invertible = std::isfinite(determinant_value) && std::fabs(determinant_value) > 0.000001f;
  if (invertible) {
    DirectX::XMFLOAT4X4 inverse_matrix = {};
    DirectX::XMStoreFloat4x4(&inverse_matrix, inverse);
    std::memcpy(camera.prev_clip_to_clip.data(), inverse_matrix.m, sizeof(camera.prev_clip_to_clip));
  }
  camera.camera_matrices_valid = camera_values_valid && invertible;
  camera.projection_valid = camera_values_valid;
  camera.camera.right = {view_rows[0][0], view_rows[0][1], view_rows[0][2]};
  camera.camera.up = {view_rows[1][0], view_rows[1][1], view_rows[1][2]};
  camera.camera.forward = {view_rows[2][0], view_rows[2][1], view_rows[2][2]};
  camera.camera.position = {view_rows[11][0], view_rows[11][1], view_rows[11][2]};
  camera.camera.position_valid = true;
  renodx::utils::dlss::temporal::OrthonormalizeCamera(&camera.camera);
  camera.jitter_offset = {jitter[0], jitter[1]};
  camera.motion_vector_scale = {1.f / static_cast<float>(render_width), 1.f / static_cast<float>(render_height)};
  camera.camera_fov = camera_fov_vertical;
  camera.camera_aspect_ratio = static_cast<float>(render_width) / static_cast<float>(render_height);
  camera.camera_near = camera_near;
  camera.camera_far = 1000000.f;
  camera.depth_inverted = true;
  camera.camera_motion_included = true;
  camera.motion_vectors_3d = false;
  camera.motion_vectors_jittered = false;

  observed_frame = true;
  if (!recording) {
    recording = std::make_unique<Recording>();
    auto& state = *recording;
    state.owner = dev;
    state.failed = true;
    const descriptor_range ranges[] = {
        {.count = 4, .type = descriptor_type::texture_shader_resource_view},
        {.binding = 4, .count = 4, .type = descriptor_type::texture_unordered_access_view},
        {.binding = 8, .count = 1, .type = descriptor_type::constant_buffer},
        {.binding = 9, .dx_register_index = 1, .count = 1, .type = descriptor_type::constant_buffer}};
    const std::array<pipeline_layout_param, 2> layout_params = {
        pipeline_layout_param(static_cast<uint32_t>(std::size(ranges)), ranges),
        pipeline_layout_param(constant_range{
            .dx_register_index = 2,
            .count = 4,
            .visibility = shader_stage::all_compute}),
    };
    const descriptor_range compose_ranges[] = {
        {.count = 5, .type = descriptor_type::texture_shader_resource_view},
        {.binding = 5, .count = 1, .type = descriptor_type::texture_unordered_access_view}};
    const std::array<pipeline_layout_param, 2> compose_layout_params = {
        pipeline_layout_param(static_cast<uint32_t>(std::size(compose_ranges)), compose_ranges),
        pipeline_layout_param(constant_range{
            .count = 6,
            .visibility = shader_stage::all_compute}),
    };
    const descriptor_range box_ranges[] = {
        {.count = 6, .type = descriptor_type::texture_shader_resource_view},
        {.binding = 6, .count = 2, .type = descriptor_type::texture_unordered_access_view}};
    const std::array<pipeline_layout_param, 2> box_layout_params = {
        pipeline_layout_param(static_cast<uint32_t>(std::size(box_ranges)), box_ranges),
        pipeline_layout_param(constant_range{
            .count = 4,
            .visibility = shader_stage::all_compute}),
    };
    const auto create = [&](pipeline_layout layout, std::span<const uint8_t> code, pipeline* out) {
      shader_desc shader = {.code = code.data(), .code_size = code.size()};
      const pipeline_subobject object = {pipeline_subobject_type::compute_shader, 1, &shader};
      return dev->create_pipeline(layout, 1, &object, out);
    };
    if (!dev->create_fence(0, fence_flags::none, &state.completion)
        || !dev->create_pipeline_layout(static_cast<uint32_t>(layout_params.size()), layout_params.data(), &state.layout)
        || !dev->create_pipeline_layout(static_cast<uint32_t>(compose_layout_params.size()), compose_layout_params.data(), &state.compose_layout)
        || !dev->create_pipeline_layout(static_cast<uint32_t>(box_layout_params.size()), box_layout_params.data(), &state.box_layout)
        || !create(state.layout, __upscaling_inputs, &state.prepare)
        || !create(state.compose_layout, __upscaling_compose, &state.compose)
        || !create(state.box_layout, __upscaling_box, &state.box)) {
      renodx::utils::log::e("fate-extra upscaling: compute setup failed.");
      return;
    }
    for (auto& slot : state.bindings) {
      if (!dev->allocate_descriptor_table(state.layout, 0, &slot.inputs)
          || !dev->allocate_descriptor_table(state.compose_layout, 0, &slot.compose)
          || !dev->allocate_descriptor_table(state.box_layout, 0, &slot.box)) {
        renodx::utils::log::e("fate-extra upscaling: descriptor allocation failed.");
        return;
      }
    }
    state.failed = false;
  }
  auto& state = *recording;
  const bool reset = camera_cut || state.last_observed_frame + 1 != frame_index;
  camera.reset = reset;
  auto& slot = state.bindings[state.submitted % state.bindings.size()];
  const bool resize = render_width != state.width || render_height != state.height
      || output_width != state.output_width || output_height != state.output_height;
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
    const auto texture = [&](uint32_t w, uint32_t h, format fmt, resource* out, resource_view* binding) {
      const resource_desc spec(w, h, 1, 1, fmt, 1, memory_heap::gpu_only, write | resource_usage::shader_resource);
      return dev->create_resource(spec, nullptr, write, out)
          && dev->create_resource_view(*out, write, resource_view_desc(fmt), binding);
    };
    constexpr auto rgba = format::r16g16b16a16_float;
    constexpr auto rgba8 = format::r8g8b8a8_unorm;
    if (!texture(render_width, render_height, format::r16g16_float, &state.motion, &state.motion_uav)
        || !dev->create_resource_view(state.motion, resource_usage::shader_resource, resource_view_desc(format::r16g16_float), &state.motion_srv)
        || !texture(render_width, render_height, format::r32_float, &state.scene_depth, &state.depth_uav)
        || !dev->create_resource_view(state.scene_depth, resource_usage::shader_resource, resource_view_desc(format::r32_float), &state.depth_srv)
        || !texture(render_width, render_height, format::r8_unorm, &state.mask, &state.mask_uav)
        || !texture(render_width, render_height, rgba8, &state.classes[0], &state.classes_uav[0])
        || !dev->create_resource_view(state.classes[0], resource_usage::shader_resource, resource_view_desc(rgba8), &state.classes_srv[0])
        || !texture(render_width, render_height, rgba8, &state.classes[1], &state.classes_uav[1])
        || !dev->create_resource_view(state.classes[1], resource_usage::shader_resource, resource_view_desc(rgba8), &state.classes_srv[1])
        || !texture(render_width, render_height, rgba, &state.box_min[0], &state.box_min_uav[0])
        || !dev->create_resource_view(state.box_min[0], resource_usage::shader_resource, resource_view_desc(rgba), &state.box_min_srv[0])
        || !texture(render_width, render_height, rgba, &state.box_max[0], &state.box_max_uav[0])
        || !dev->create_resource_view(state.box_max[0], resource_usage::shader_resource, resource_view_desc(rgba), &state.box_max_srv[0])
        || !texture(render_width, render_height, rgba, &state.box_min[1], &state.box_min_uav[1])
        || !dev->create_resource_view(state.box_min[1], resource_usage::shader_resource, resource_view_desc(rgba), &state.box_min_srv[1])
        || !texture(render_width, render_height, rgba, &state.box_max[1], &state.box_max_uav[1])
        || !dev->create_resource_view(state.box_max[1], resource_usage::shader_resource, resource_view_desc(rgba), &state.box_max_srv[1])
        || !texture(output_width, output_height, rgba, &state.upscaled, &state.upscaled_uav)
        || !dev->create_resource_view(state.upscaled, resource_usage::shader_resource, resource_view_desc(rgba), &state.upscaled_srv)) {
      renodx::utils::log::e("fate-extra upscaling: texture allocation failed.");
      state.failed = true;
      return;
    }
    state.width = render_width;
    state.height = render_height;
    state.output_width = output_width;
    state.output_height = output_height;
  }
  const buffer_range taau_constants{taau_range->buffer, taau_range->offset, 512};
  const buffer_range view_constants{view_range->buffer, view_range->offset, 2560};
  const auto taau_buffer_size = dev->get_resource_desc(taau_range->buffer).buffer.size;
  const auto view_buffer_size = dev->get_resource_desc(view_range->buffer).buffer.size;
  if (taau_buffer_size < taau_constants.offset + taau_constants.size
      || view_buffer_size < view_constants.offset + view_constants.size) {
    static bool logged_constant_size = false;
    if (!logged_constant_size) {
      logged_constant_size = true;
      renodx::utils::log::e("fate-extra upscaling: constant buffers are smaller than the required binding sizes.");
    }
    return;
  }
  if (slot.output_uav.handle) dev->destroy_resource_view(slot.output_uav);
  slot.output_uav = {};
  if (!dev->create_resource_view(output, write, resource_view_desc(format::r16g16b16a16_float), &slot.output_uav)) {
    static bool logged_output_view = false;
    if (!logged_output_view) {
      logged_output_view = true;
      renodx::utils::log::e("fate-extra upscaling: missing TAA output view.");
    }
    return;
  }
  const uint32_t current_class = state.class_index;
  const uint32_t previous_class = current_class ^ 1u;
  const resource_view inputs[] = {depth_view, velocity_view, stencil_view, state.classes_srv[previous_class]};
  dev->update_descriptors({.table = slot.inputs, .count = 4, .type = descriptor_type::texture_shader_resource_view, .descriptors = inputs});
  const resource_view outputs[] = {state.motion_uav, state.depth_uav, state.mask_uav, state.classes_uav[current_class]};
  dev->update_descriptors({.table = slot.inputs, .binding = 4, .count = 4, .type = descriptor_type::texture_unordered_access_view, .descriptors = outputs});
  dev->update_descriptors({.table = slot.inputs, .binding = 8, .count = 1, .type = descriptor_type::constant_buffer, .descriptors = &taau_constants});
  dev->update_descriptors({.table = slot.inputs, .binding = 9, .count = 1, .type = descriptor_type::constant_buffer, .descriptors = &view_constants});
  const resource_view compose_inputs[] = {state.upscaled_srv, state.classes_srv[current_class], color_view, state.box_min_srv[current_class], state.box_max_srv[current_class]};
  dev->update_descriptors({.table = slot.compose, .count = 5, .type = descriptor_type::texture_shader_resource_view, .descriptors = compose_inputs});
  const resource_view compose_outputs[] = {slot.output_uav};
  dev->update_descriptors({.table = slot.compose, .binding = 5, .count = 1, .type = descriptor_type::texture_unordered_access_view, .descriptors = compose_outputs});
  const resource_view box_inputs[] = {color_view, state.motion_srv, state.depth_srv, state.classes_srv[current_class], state.box_min_srv[previous_class], state.box_max_srv[previous_class]};
  dev->update_descriptors({.table = slot.box, .count = 6, .type = descriptor_type::texture_shader_resource_view, .descriptors = box_inputs});
  const resource_view box_outputs[] = {state.box_min_uav[current_class], state.box_max_uav[current_class]};
  dev->update_descriptors({.table = slot.box, .binding = 6, .count = 2, .type = descriptor_type::texture_unordered_access_view, .descriptors = box_outputs});
  const bool marked_enabled = options::ghosting_marked_pixels != 0.f;
  const bool lost_motion_enabled = options::ghosting_lost_motion != 0.f;
  const GhostingParameters ghosting = {
      .marked_enabled = (marked_enabled ? 1u : 0u),
      .lost_motion_enabled = (lost_motion_enabled ? 1u : 0u),
      .history_valid = ((!reset && !resize) ? 1u : 0u),
      .strength = std::clamp(options::ghosting_strength / 100.f, 0.f, 1.f),
  };
  state.pending = list;
  list->barrier(state.classes[previous_class], write, read);
  list->bind_pipeline(pipeline_stage::all_compute, state.prepare);
  list->bind_descriptor_tables(shader_stage::compute, state.layout, 0, 1, &slot.inputs);
  list->push_constants(shader_stage::all_compute, state.layout, 1u, 0u, 4u, &ghosting);
  list->dispatch((render_width + 7) / 8, (render_height + 7) / 8, 1);
  list->barrier(state.classes[previous_class], read, write);
  list->barrier(state.motion, write, read);
  list->barrier(state.scene_depth, write, read);
  list->barrier(state.mask, write, read);
  if (options::upscaler == static_cast<float>(options::Upscaler::FSR)
      || options::upscaler == static_cast<float>(options::Upscaler::DLSS)) {
    const auto native = [](resource value) { return reinterpret_cast<ID3D12Resource*>(value.handle); };
    const EvaluateInputs evaluate_inputs = {
        .color = native(color),
        .depth = native(state.scene_depth),
        .motion = native(state.motion),
        .reactive = ((marked_enabled || lost_motion_enabled) ? native(state.mask) : nullptr),
        .output = native(state.upscaled),
        .render_width = render_width,
        .render_height = render_height,
        .output_width = output_width,
        .output_height = output_height,
        .jitter_x = jitter[0],
        .jitter_y = jitter[1],
        .pre_exposure = pre_exposure,
        .camera_near = camera_near,
        .camera_fov_vertical = camera_fov_vertical,
        .reset = camera_cut || state.last_upscaled_frame + 1 != frame_index,
        .camera = &camera,
    };
    auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(list->get_native());
    bool ok = false;
    if (options::upscaler == static_cast<float>(options::Upscaler::FSR)) {
      ok = fsr::Evaluate(native_list, reinterpret_cast<ID3D12Device*>(dev->get_native()), evaluate_inputs);
    } else if (options::upscaler == static_cast<float>(options::Upscaler::DLSS)) {
      ok = streamline::EvaluateDlss(native_list, static_cast<uint32_t>(frame_index), evaluate_inputs);
    }
    list->bind_descriptor_tables(shader_stage::compute, state.layout, 0, 0, nullptr);
    if (ok) {
      const bool clamp_enabled = options::ghosting_clamp != 0.f;
      const float stability = std::clamp(options::ghosting_stability / 100.f, 0.f, 1.f);
      list->barrier(state.upscaled, write, read);
      list->barrier(output, write, write);
      list->barrier(state.classes[current_class], write, read);
      if (clamp_enabled) {
        list->barrier(state.box_min[previous_class], write, read);
        list->barrier(state.box_max[previous_class], write, read);
        const BoxParameters box = {
            .jitter_x = jitter[0],
            .jitter_y = jitter[1],
            .stability = stability,
            .history_valid = ((!reset && !resize && state.last_box_frame + 1 == frame_index) ? 1u : 0u),
        };
        list->bind_pipeline(pipeline_stage::all_compute, state.box);
        list->bind_descriptor_tables(shader_stage::compute, state.box_layout, 0, 1, &slot.box);
        list->push_constants(shader_stage::all_compute, state.box_layout, 1u, 0u, 4u, &box);
        list->dispatch((render_width + 7) / 8, (render_height + 7) / 8, 1);
        list->barrier(state.box_min[previous_class], read, write);
        list->barrier(state.box_max[previous_class], read, write);
        list->barrier(state.box_min[current_class], write, read);
        list->barrier(state.box_max[current_class], write, read);
        state.last_box_frame = frame_index;
      }
      list->bind_pipeline(pipeline_stage::all_compute, state.compose);
      list->bind_descriptor_tables(shader_stage::compute, state.compose_layout, 0, 1, &slot.compose);
      const ComposeParameters compose = {
          .show_mask = (options::ghosting_show_mask != 0.f) ? 1u : 0u,
          .clamp_enabled = clamp_enabled ? 1u : 0u,
          .strength = std::clamp(options::ghosting_strength / 100.f, 0.f, 1.f),
          .jitter_x = jitter[0],
          .jitter_y = jitter[1],
          .stability = stability,
      };
      list->push_constants(shader_stage::all_compute, state.compose_layout, 1u, 0u, 6u, &compose);
      list->dispatch((output_width + 7) / 8, (output_height + 7) / 8, 1);
      list->barrier(state.upscaled, read, write);
      list->barrier(state.classes[current_class], read, write);
      if (clamp_enabled) {
        list->barrier(state.box_min[current_class], read, write);
        list->barrier(state.box_max[current_class], read, write);
      }
      state.last_upscaled_frame = frame_index;
    }
  }
  frame_inputs = FrameInputs{
      .color = color,
      .output = output,
      .output_uav = output_view,
      .depth = state.scene_depth,
      .motion = state.motion,
      .render_width = render_width,
      .render_height = render_height,
      .output_width = output_width,
      .output_height = output_height,
      .jitter_x = jitter[0],
      .jitter_y = jitter[1],
      .pre_exposure = pre_exposure,
      .camera_near = camera_near,
      .camera_fov_vertical = camera_fov_vertical,
      .camera_cut = reset,
      .camera = camera,
  };
  state.last_observed_frame = frame_index;
  state.class_index = previous_class;
  list->barrier(state.motion, read, write);
  list->barrier(state.scene_depth, read, write);
  list->barrier(state.mask, read, write);
  snapshot->Apply();
}

}  // namespace fate_extra::upscaling
