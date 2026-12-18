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

#include <embed/upscaling_compose.h>
#include <embed/upscaling_inputs.h>
#include <include/reshade.hpp>

#include "../../../utils/dlss/debug.hpp"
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
  resource_view output_uav = {};
  uint64_t retire = 0u;
};

struct Recording {
  device* owner = nullptr;
  pipeline_layout layout = {};
  pipeline_layout compose_layout = {};
  pipeline prepare = {};
  pipeline compose = {};
  resource motion = {}, scene_depth = {}, upscaled = {};
  resource_view motion_uav = {}, depth_uav = {}, upscaled_uav = {}, upscaled_srv = {};
  uint32_t width = 0, height = 0;
  uint32_t output_width = 0, output_height = 0;
  uint64_t last_upscaled_frame = UINT64_MAX;
  std::array<FrameBindings, 3> bindings = {};
  fence completion = {};
  uint64_t submitted = 0;
  command_list* pending = nullptr;
  command_queue* executing_queue = nullptr;
  bool failed = false;
  std::optional<renodx::utils::dlss::debug::TaggedResourceProviderHandle> debug_provider;

  void ReleaseTextures() {
    for (auto& slot : bindings) {
      if (slot.output_uav.handle) owner->destroy_resource_view(slot.output_uav);
      slot.output_uav = {};
    }
    for (auto* view : {&motion_uav, &depth_uav, &upscaled_uav, &upscaled_srv}) {
      if (view->handle) owner->destroy_resource_view(*view);
      *view = {};
    }
    for (auto* texture : {&motion, &scene_depth, &upscaled}) {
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
  fsr::DestroyContext();
  if (state.debug_provider) {
    renodx::utils::dlss::debug::UnregisterTaggedResourceProvider(*state.debug_provider);
  }
  for (const auto& slot : state.bindings) {
    if (slot.inputs.handle) dev->free_descriptor_table(slot.inputs);
    if (slot.compose.handle) dev->free_descriptor_table(slot.compose);
  }
  state.ReleaseTextures();
  if (state.prepare.handle) dev->destroy_pipeline(state.prepare);
  if (state.compose.handle) dev->destroy_pipeline(state.compose);
  if (state.layout.handle) dev->destroy_pipeline_layout(state.layout);
  if (state.compose_layout.handle) dev->destroy_pipeline_layout(state.compose_layout);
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
  const auto log_once = [](bool* logged, const char* message) {
    if (*logged) return;
    *logged = true;
    renodx::utils::log::i("fate-extra upscaling: ", message);
  };
  static bool logged_entry = false;
  log_once(&logged_entry, "TAAU dispatch hook fired.");
  auto* dev = list->get_device();
  if (options::upscaler == static_cast<float>(options::Upscaler::TAAU)
      && options::frame_generation == static_cast<float>(options::FrameGeneration::OFF)) {
    static bool logged_taau = false;
    log_once(&logged_taau, "Upscaler is TAAU; leaving the game's pass alone.");
    return;
  }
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
  std::array<std::array<float, 4>, 4> taau_rows;
  std::array<std::array<float, 4>, 17> view_rows;
  if (!snapshot || !taau_range || !view_range
      || !ReadRows(dev, *taau_range, {0, 26, 27, 28}, &taau_rows)
      || !ReadRows(dev, *view_range, {20, 21, 22, 32, 33, 34, 35, 40, 41, 42, 43, 71, 126, 127, 128, 129, 139},
                   &view_rows)) {
    static bool logged_constants = false;
    log_once(&logged_constants, "TAAU constants or command list snapshot unavailable.");
    return;
  }
  const auto color_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 1);
  const auto depth_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 2);
  const auto velocity_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::shader_resource_view, 3);
  const auto output_view = renodx::utils::state::GetBoundResourceView(list, shader_stage::compute, descriptor_type::unordered_access_view, 0);
  if (!color_view.handle || !depth_view.handle || !velocity_view.handle || !output_view.handle) {
    static bool logged_views = false;
    log_once(&logged_views, "TAAU input/output views unavailable.");
    return;
  }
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
  float pre_exposure = view_rows[16][2];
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
  camera.reset = camera_cut;

  const bool camera_valid = camera.camera_matrices_valid && camera.projection_valid
                            && camera.camera.valid && camera.camera.position_valid;
  static bool logged_camera = false;
  static bool logged_invalid_camera = false;
  if (!logged_camera) {
    logged_camera = true;
    logged_invalid_camera = !camera_valid;
    renodx::utils::log::i("fate-extra upscaling: camera matrices_valid=", camera.camera_matrices_valid,
                          " projection_valid=", camera.projection_valid, " camera_valid=", camera.camera.valid,
                          " position_valid=", camera.camera.position_valid, " fov=", camera.camera_fov,
                          " near=", camera.camera_near);
  } else if (!camera_valid && !logged_invalid_camera) {
    logged_invalid_camera = true;
    renodx::utils::log::i("fate-extra upscaling: camera inputs became invalid: matrices_valid=",
                          camera.camera_matrices_valid, " projection_valid=", camera.projection_valid,
                          " camera_valid=", camera.camera.valid, " position_valid=", camera.camera.position_valid,
                          " fov=", camera.camera_fov, " near=", camera.camera_near);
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
    const pipeline_layout_param param(static_cast<uint32_t>(std::size(ranges)), ranges);
    const descriptor_range compose_ranges[] = {
        {.count = 1, .type = descriptor_type::texture_shader_resource_view},
        {.binding = 1, .count = 1, .type = descriptor_type::texture_unordered_access_view}};
    const pipeline_layout_param compose_param(static_cast<uint32_t>(std::size(compose_ranges)), compose_ranges);
    const auto create = [&](pipeline_layout layout, std::span<const uint8_t> code, pipeline* out) {
      shader_desc shader = {.code = code.data(), .code_size = code.size()};
      const pipeline_subobject object = {pipeline_subobject_type::compute_shader, 1, &shader};
      return dev->create_pipeline(layout, 1, &object, out);
    };
    if (!dev->create_fence(0, fence_flags::none, &state.completion)
        || !dev->create_pipeline_layout(1, &param, &state.layout)
        || !dev->create_pipeline_layout(1, &compose_param, &state.compose_layout)
        || !create(state.layout, __upscaling_inputs, &state.prepare)
        || !create(state.compose_layout, __upscaling_compose, &state.compose)) {
      renodx::utils::log::e("fate-extra upscaling: compute setup failed.");
      return;
    }
    for (auto& slot : state.bindings) {
      if (!dev->allocate_descriptor_table(state.layout, 0, &slot.inputs)
          || !dev->allocate_descriptor_table(state.compose_layout, 0, &slot.compose)) {
        renodx::utils::log::e("fate-extra upscaling: descriptor allocation failed.");
        return;
      }
    }
    state.debug_provider = renodx::utils::dlss::debug::RegisterTaggedResourceProvider(dev, "fate-extra");
    state.failed = false;
  }
  auto& state = *recording;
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
    if (!texture(render_width, render_height, format::r16g16_float, &state.motion, &state.motion_uav)
        || !texture(render_width, render_height, format::r32_float, &state.scene_depth, &state.depth_uav)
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
    renodx::utils::log::e("fate-extra upscaling: constant buffers are smaller than the required binding sizes.");
    return;
  }
  if (slot.output_uav.handle) dev->destroy_resource_view(slot.output_uav);
  slot.output_uav = {};
  if (!dev->create_resource_view(output, write, resource_view_desc(format::r16g16b16a16_float), &slot.output_uav)) {
    renodx::utils::log::e("fate-extra upscaling: missing TAA output view.");
    return;
  }
  const resource_view inputs[] = {depth_view, velocity_view};
  dev->update_descriptors({.table = slot.inputs, .count = 2, .type = descriptor_type::texture_shader_resource_view, .descriptors = inputs});
  const resource_view outputs[] = {state.motion_uav, state.depth_uav};
  dev->update_descriptors({.table = slot.inputs, .binding = 2, .count = 2, .type = descriptor_type::texture_unordered_access_view, .descriptors = outputs});
  dev->update_descriptors({.table = slot.inputs, .binding = 4, .count = 1, .type = descriptor_type::constant_buffer, .descriptors = &taau_constants});
  dev->update_descriptors({.table = slot.inputs, .binding = 5, .count = 1, .type = descriptor_type::constant_buffer, .descriptors = &view_constants});
  const resource_view compose_inputs[] = {state.upscaled_srv};
  dev->update_descriptors({.table = slot.compose, .count = 1, .type = descriptor_type::texture_shader_resource_view, .descriptors = compose_inputs});
  const resource_view compose_outputs[] = {slot.output_uav};
  dev->update_descriptors({.table = slot.compose, .binding = 1, .count = 1, .type = descriptor_type::texture_unordered_access_view, .descriptors = compose_outputs});
  state.pending = list;
  list->bind_pipeline(pipeline_stage::all_compute, state.prepare);
  list->bind_descriptor_tables(shader_stage::compute, state.layout, 0, 1, &slot.inputs);
  list->dispatch((render_width + 7) / 8, (render_height + 7) / 8, 1);
  list->barrier(state.motion, write, read);
  list->barrier(state.scene_depth, write, read);
  if (options::upscaler == static_cast<float>(options::Upscaler::FSR)
      || options::upscaler == static_cast<float>(options::Upscaler::DLSS)) {
    const auto native = [](resource value) { return reinterpret_cast<ID3D12Resource*>(value.handle); };
    const EvaluateInputs evaluate_inputs = {
        .color = native(color),
        .depth = native(state.scene_depth),
        .motion = native(state.motion),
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
      list->barrier(state.upscaled, write, read);
      list->barrier(output, write, write);
      list->bind_pipeline(pipeline_stage::all_compute, state.compose);
      list->bind_descriptor_tables(shader_stage::compute, state.compose_layout, 0, 1, &slot.compose);
      list->dispatch((output_width + 7) / 8, (output_height + 7) / 8, 1);
      list->barrier(state.upscaled, read, write);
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
      .camera_cut = camera_cut,
      .camera = camera,
  };
  if (state.debug_provider) {
    const renodx::utils::dlss::debug::TaggedResource resources[] = {
        {.tag = renodx::utils::dlss::debug::Tag::DEPTH, .resource = state.scene_depth, .frame_index = frame_index, .name = "scene_depth"},
        {.tag = renodx::utils::dlss::debug::Tag::MOTION_VECTORS, .resource = state.motion, .frame_index = frame_index, .name = "motion_pixels"},
        {.tag = renodx::utils::dlss::debug::Tag::INPUT_COLOR, .resource = color, .frame_index = frame_index, .name = "taau_input_color"},
        {.tag = renodx::utils::dlss::debug::Tag::SCALING_OUTPUT_COLOR, .resource = state.upscaled, .frame_index = frame_index, .name = "upscaled"},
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
