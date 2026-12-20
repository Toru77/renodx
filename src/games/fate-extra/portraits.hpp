#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <vector>

#include <embed/0x703E1A8A.h>
#include <embed/portrait_3x.h>
#include <embed/portrait_composite_ps.h>
#include <embed/portrait_composite_vs.h>
#include <include/reshade.hpp>
#ifdef FATE_EXTRA_TRACY
#include <tracy/Tracy.hpp>
#endif

#include "../../utils/log.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/shader.hpp"
#include "../../utils/state.hpp"
#include "./options.hpp"

namespace fate_extra::portraits {

using namespace reshade::api;

inline constexpr uint32_t PORTRAIT_SHADER_HASH = 0x703E1A8Au;
inline constexpr uint32_t MAX_TARGET_SIZE = 16384u;
inline constexpr float ASPECT_TOLERANCE = 0.02f;

struct __declspec(uuid("f3a4d9c6-5b2e-4c7a-9e81-6d2f1a0b4c3e")) CommandListState {
  uint32_t render_pass_depth = 0u;
  bool active = false;
  std::atomic_bool has_target_refs = false;
  std::vector<uint64_t> target_ids;
  std::optional<renodx::utils::state::CommandListSnapshot> snapshot;
  resource target = {};
  resource_view original_rtv = {};
  descriptor_table table = {};
  pipeline portrait_pipeline = {};
  pipeline composite_pipeline = {};
  pipeline_layout composite_layout = {};
  uint32_t scale = 0u;
  viewport original_viewport = {};
  rect original_scissor = {};
};

struct Target {
  resource texture = {};
  resource_view rtv = {};
  resource_view srv = {};
  descriptor_table table = {};
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint64_t id = 0u;
  uint32_t live_refs = 0u;
};

struct RetiredTarget {
  Target target = {};
  uint64_t required_present = 0u;
};

struct PipelineSource {
  device* owner = nullptr;
  pipeline original = {};
  uint64_t generation = 0u;
  pipeline_layout layout = {};
  pipeline_subobject* subobjects = nullptr;
  uint32_t subobject_count = 0u;
  uint32_t pixel_index = 0u;
};

struct ReplacementPipeline {
  device* owner = nullptr;
  pipeline original = {};
  uint64_t generation = 0u;
  uint32_t scale = 0u;
  pipeline pipeline = {};
};

struct State {
  std::shared_mutex mutex;
  device* owner = nullptr;
  pipeline_layout composite_layout = {};
  pipeline composite_pipeline = {};
  std::vector<PipelineSource> sources;
  std::vector<ReplacementPipeline> replacements;
  Target target = {};
  std::vector<RetiredTarget> retired;
  fence completion = {};
  uint64_t present_count = 0u;
  uint64_t fence_value = 0u;
  command_queue* queue = nullptr;
  swapchain* chain = nullptr;
  device* chain_device = nullptr;
  uint32_t swapchain_width = 0u;
  uint32_t swapchain_height = 0u;
  uint64_t next_target_id = 1u;
};
inline State state;

inline void DestroyTarget(device* dev, Target& target) {
  if (dev != nullptr) {
    if (target.table.handle != 0u) dev->free_descriptor_table(target.table);
    if (target.srv.handle != 0u) dev->destroy_resource_view(target.srv);
    if (target.rtv.handle != 0u) dev->destroy_resource_view(target.rtv);
    if (target.texture.handle != 0u) dev->destroy_resource(target.texture);
  }
  target = {};
}

inline void ReleaseTargetRef(uint64_t id, bool submitted) {
  Target* target = nullptr;
  RetiredTarget* retired = nullptr;
  if (state.target.id == id) {
    target = &state.target;
  } else {
    for (auto& entry : state.retired) {
      if (entry.target.id == id) {
        retired = &entry;
        target = &entry.target;
        break;
      }
    }
  }
  if (target == nullptr) return;
  if (target->live_refs > 0u) --target->live_refs;
  if (submitted && retired != nullptr) {
    retired->required_present = std::max(retired->required_present, state.present_count + 1u);
  }
}

inline void Destroy(device* source) {
  std::unique_lock lock(state.mutex);
  if (source != nullptr && source != state.owner) {
    std::vector<PipelineSource> removed_sources;
    for (auto it = state.sources.begin(); it != state.sources.end();) {
      if (it->owner == source) {
        removed_sources.push_back(std::move(*it));
        it = state.sources.erase(it);
      } else {
        ++it;
      }
    }
    if (state.chain_device == source) {
      state.chain = nullptr;
      state.chain_device = nullptr;
      state.swapchain_width = 0u;
      state.swapchain_height = 0u;
    }
    lock.unlock();
    for (const auto& entry : removed_sources) {
      if (entry.subobjects != nullptr) {
        renodx::utils::pipeline::DestroyPipelineSubobjects(entry.subobjects, entry.subobject_count);
      }
    }
    return;
  }
  device* dev = state.owner != nullptr ? state.owner : source;
  state.owner = nullptr;
  state.chain = nullptr;
  state.chain_device = nullptr;
  state.swapchain_width = 0u;
  state.swapchain_height = 0u;
  auto queue = state.queue;
  state.queue = nullptr;
  auto completion = state.completion;
  state.completion = {};
  const auto fence_value = state.fence_value;
  state.fence_value = 0u;
  state.present_count = 0u;
  state.next_target_id = 1u;
  auto target = state.target;
  state.target = {};
  auto retired = std::move(state.retired);
  state.retired.clear();
  auto sources = std::move(state.sources);
  state.sources.clear();
  auto replacements = std::move(state.replacements);
  state.replacements.clear();
  auto composite_pipeline = state.composite_pipeline;
  state.composite_pipeline = {};
  auto composite_layout = state.composite_layout;
  state.composite_layout = {};
  lock.unlock();

  if (queue != nullptr) queue->wait_idle();
  if (dev != nullptr && completion.handle != 0u && fence_value != 0u
      && (!dev->wait(completion, fence_value) || dev->get_completed_fence_value(completion) == UINT64_MAX)) {
    renodx::utils::log::e("fate-extra portraits: final GPU wait failed.");
  }
  for (auto& retired_target : retired) DestroyTarget(dev, retired_target.target);
  DestroyTarget(dev, target);
  if (dev != nullptr) {
    for (const auto& replacement : replacements) {
      if (replacement.pipeline.handle != 0u) dev->destroy_pipeline(replacement.pipeline);
    }
    if (composite_pipeline.handle != 0u) dev->destroy_pipeline(composite_pipeline);
    if (composite_layout.handle != 0u) dev->destroy_pipeline_layout(composite_layout);
    if (completion.handle != 0u) dev->destroy_fence(completion);
  }
  for (const auto& entry : sources) {
    if (entry.subobjects != nullptr) {
      renodx::utils::pipeline::DestroyPipelineSubobjects(entry.subobjects, entry.subobject_count);
    }
  }
}

inline void OnDestroyQueue(command_queue* queue) {
  if (queue == nullptr) return;
  {
    std::unique_lock lock(state.mutex);
    if (state.queue != queue) return;
    state.queue = nullptr;
  }
  queue->wait_idle();
}

inline void OnExecute(command_queue* queue, command_list* list) {
  if (queue == nullptr || list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr || !list_state->has_target_refs.load(std::memory_order_acquire)) return;
  std::unique_lock lock(state.mutex);
  if (state.owner != nullptr && queue->get_device() == state.owner) {
    state.queue = queue;
  }
  for (const auto id : list_state->target_ids) ReleaseTargetRef(id, true);
  list_state->target_ids.clear();
  list_state->has_target_refs.store(false, std::memory_order_release);
}

inline void OnPresent(command_queue* queue, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  if (queue == nullptr) return;
  std::vector<RetiredTarget> destroyed;
  std::unique_lock lock(state.mutex);
  if (state.owner == nullptr || queue->get_device() != state.owner) return;
  state.queue = queue;
  ++state.present_count;
  if (state.retired.empty()) return;

  auto* dev = state.owner;
  bool signaled = false;
  if (state.completion.handle != 0u) {
    if (queue->signal(state.completion, state.present_count)) {
      state.fence_value = state.present_count;
      signaled = true;
    } else {
      static bool logged_signal = false;
      if (!logged_signal) {
        logged_signal = true;
        renodx::utils::log::e("fate-extra portraits: could not retire portrait targets on the presentation queue.");
      }
    }
  }
  if (signaled) {
    const auto completed = dev->get_completed_fence_value(state.completion);
    if (completed != UINT64_MAX) {
      for (auto it = state.retired.begin(); it != state.retired.end();) {
        if (it->target.live_refs == 0u && it->required_present <= completed) {
          destroyed.push_back(*it);
          it = state.retired.erase(it);
        } else {
          ++it;
        }
      }
    }
  }
  lock.unlock();
  for (auto& retired_target : destroyed) DestroyTarget(dev, retired_target.target);
}

inline void OnInitSwapchain(swapchain* chain, bool) {
  if (chain == nullptr) return;
  auto* dev = chain->get_device();
  if (dev == nullptr || dev->get_api() != device_api::d3d12) return;
  const auto back_buffer = chain->get_current_back_buffer();
  if (back_buffer.handle == 0u) return;
  const auto desc = dev->get_resource_desc(back_buffer);
  if (desc.texture.width == 0u || desc.texture.height == 0u) return;
  std::unique_lock lock(state.mutex);
  state.chain = chain;
  state.chain_device = dev;
  state.swapchain_width = desc.texture.width;
  state.swapchain_height = desc.texture.height;
}

inline void OnDestroySwapchain(swapchain* chain, bool) {
  if (chain == nullptr) return;
  std::unique_lock lock(state.mutex);
  if (state.chain != chain) return;
  state.chain = nullptr;
  state.chain_device = nullptr;
  state.swapchain_width = 0u;
  state.swapchain_height = 0u;
}

inline void OnInitCommandList(command_list* list) {
  if (list == nullptr || list->get_device() == nullptr || list->get_device()->get_api() != device_api::d3d12) return;
  if (list->get_private_data<CommandListState>() != nullptr) return;
  list->create_private_data<CommandListState>();
}

inline void OnResetCommandList(command_list* list) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr) return;
  {
    std::unique_lock lock(state.mutex);
    for (const auto id : list_state->target_ids) ReleaseTargetRef(id, false);
    list_state->target_ids.clear();
  }
  list_state->has_target_refs.store(false, std::memory_order_release);
  list_state->render_pass_depth = 0u;
  list_state->active = false;
  list_state->snapshot.reset();
  list_state->target = {};
  list_state->original_rtv = {};
  list_state->table = {};
  list_state->portrait_pipeline = {};
  list_state->composite_pipeline = {};
  list_state->composite_layout = {};
  list_state->scale = 0u;
}

inline void OnDestroyCommandList(command_list* list) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr) return;
  {
    std::unique_lock lock(state.mutex);
    for (const auto id : list_state->target_ids) ReleaseTargetRef(id, false);
    list_state->target_ids.clear();
  }
  list->destroy_private_data<CommandListState>();
}

inline void OnBeginRenderPass(command_list* list, uint32_t, const render_pass_render_target_desc*, const render_pass_depth_stencil_desc*) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr) return;
  ++list_state->render_pass_depth;
}

inline void OnEndRenderPass(command_list* list) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr || list_state->render_pass_depth == 0u) return;
  --list_state->render_pass_depth;
}

inline void OnInitPipeline(renodx::utils::pipeline::PipelineInfo* info, uint32_t subobject_count, const pipeline_subobject* subobjects) {
  if (info == nullptr || info->device == nullptr || info->device->get_api() != device_api::d3d12
      || info->pipeline.handle == 0u || subobjects == nullptr || subobject_count == 0u) {
    return;
  }
  uint32_t pixel_index = UINT32_MAX;
  for (const auto& shader : info->shader_details) {
    if (shader.stage == pipeline_stage::pixel_shader && shader.shader_hash == PORTRAIT_SHADER_HASH) {
      pixel_index = shader.subobject_index;
      break;
    }
  }
  if (pixel_index >= subobject_count || subobjects[pixel_index].type != pipeline_subobject_type::pixel_shader) return;
  const blend_desc* blend = nullptr;
  uint32_t sample_count = 1u;
  for (uint32_t i = 0u; i < subobject_count; ++i) {
    if (subobjects[i].type == pipeline_subobject_type::blend_state && subobjects[i].count == 1u && subobjects[i].data != nullptr) {
      blend = static_cast<const blend_desc*>(subobjects[i].data);
    } else if (subobjects[i].type == pipeline_subobject_type::sample_count && subobjects[i].count == 1u && subobjects[i].data != nullptr) {
      sample_count = *static_cast<const uint32_t*>(subobjects[i].data);
    }
  }
  if (blend == nullptr || sample_count != 1u
      || !blend->blend_enable[0] || blend->logic_op_enable[0]
      || blend->source_color_blend_factor[0] != blend_factor::source_alpha
      || blend->dest_color_blend_factor[0] != blend_factor::one_minus_source_alpha
      || blend->color_blend_op[0] != blend_op::add
      || blend->source_alpha_blend_factor[0] != blend_factor::zero
      || blend->dest_alpha_blend_factor[0] != blend_factor::one_minus_source_alpha
      || blend->alpha_blend_op[0] != blend_op::add
      || blend->render_target_write_mask[0] != 0xFu
      || blend->alpha_to_coverage_enable) {
    return;
  }
  auto* cloned = renodx::utils::pipeline::ClonePipelineSubObjects(subobjects, subobject_count);
  if (cloned == nullptr) return;
  std::unique_lock lock(state.mutex);
  for (const auto& source : state.sources) {
    if (source.owner == info->device && source.original.handle == info->pipeline.handle && source.generation == info->generation) {
      renodx::utils::pipeline::DestroyPipelineSubobjects(cloned, subobject_count);
      return;
    }
  }
  state.sources.push_back({
      .owner = info->device,
      .original = info->pipeline,
      .generation = info->generation,
      .layout = info->layout,
      .subobjects = cloned,
      .subobject_count = subobject_count,
      .pixel_index = pixel_index,
  });
}

inline bool OnDraw(command_list* list) {
  if (list == nullptr) return true;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr) return true;
  list_state->active = false;
  list_state->snapshot.reset();
  list_state->target = {};
  list_state->original_rtv = {};
  list_state->table = {};
  list_state->portrait_pipeline = {};
  list_state->composite_pipeline = {};
  list_state->composite_layout = {};
  list_state->scale = 0u;

  const float setting = options::smooth_portraits;
  const uint32_t scale = (setting == 1.f ? 2u : (setting == 2.f ? 3u : 0u));
  if (scale == 0u) return true;

  auto* dev = list->get_device();
  if (dev == nullptr || dev->get_api() != device_api::d3d12) {
    static bool logged_api = false;
    if (!logged_api) {
      logged_api = true;
      renodx::utils::log::w("fate-extra portraits: device is not D3D12.");
    }
    return true;
  }
  if (list_state->render_pass_depth != 0u) return true;

  auto snapshot = renodx::utils::state::GetSnapshot(list);
  if (!snapshot.has_value()) {
    static bool logged_snapshot = false;
    if (!logged_snapshot) {
      logged_snapshot = true;
      renodx::utils::log::w("fate-extra portraits: command list snapshot unavailable.");
    }
    return true;
  }
  const auto* compat = renodx::utils::state::GetCurrentState(list);
  if (compat == nullptr) {
    static bool logged_compat = false;
    if (!logged_compat) {
      logged_compat = true;
      renodx::utils::log::w("fate-extra portraits: command list state unavailable.");
    }
    return true;
  }
  const auto tables_it = compat->descriptor_tables.find(shader_stage::all_graphics);
  const bool has_graphics_tables = tables_it != compat->descriptor_tables.end()
                                   && std::ranges::any_of(tables_it->second.second, [](const descriptor_table& table) {
                                        return table.handle != 0u;
                                      });
  if (compat->render_targets.size() != 1u || compat->render_targets[0].handle == 0u
      || compat->viewports.size() != 1u || compat->scissor_rects.size() != 1u
      || compat->primitive_topology == primitive_topology::undefined || !has_graphics_tables) {
    static bool logged_state = false;
    if (!logged_state) {
      logged_state = true;
      renodx::utils::log::w("fate-extra portraits: portrait draw state is not supported.");
    }
    return true;
  }
  const auto original_viewport = compat->viewports[0];
  const auto original_scissor = compat->scissor_rects[0];
  if (!std::isfinite(original_viewport.x) || !std::isfinite(original_viewport.y)
      || !std::isfinite(original_viewport.width) || !std::isfinite(original_viewport.height)
      || original_viewport.width <= 0.f || original_viewport.height <= 0.f
      || original_viewport.x < 0.f || original_viewport.y < 0.f) {
    return true;
  }
  const float viewport_aspect = original_viewport.width / original_viewport.height;
  {
    const std::shared_lock lock(state.mutex);
    if (state.swapchain_width == 0u || state.swapchain_height == 0u) {
      static bool logged_swapchain = false;
      if (!logged_swapchain) {
        logged_swapchain = true;
        renodx::utils::log::w("fate-extra portraits: swapchain size unavailable.");
      }
      return true;
    }
    const float swapchain_aspect = static_cast<float>(state.swapchain_width) / static_cast<float>(state.swapchain_height);
    if (std::fabs(viewport_aspect - swapchain_aspect) / swapchain_aspect <= ASPECT_TOLERANCE) return true;
  }
  const double right = (static_cast<double>(original_viewport.x) + original_viewport.width) * static_cast<double>(scale);
  const double bottom = (static_cast<double>(original_viewport.y) + original_viewport.height) * static_cast<double>(scale);
  if (!std::isfinite(right) || !std::isfinite(bottom) || right <= 0.0 || bottom <= 0.0
      || right > static_cast<double>(MAX_TARGET_SIZE) || bottom > static_cast<double>(MAX_TARGET_SIZE)) {
    static bool logged_size = false;
    if (!logged_size) {
      logged_size = true;
      renodx::utils::log::w("fate-extra portraits: portrait target size exceeds 16384.");
    }
    return true;
  }
  const auto target_width = static_cast<uint32_t>(std::ceil(right));
  const auto target_height = static_cast<uint32_t>(std::ceil(bottom));
  if (target_width == 0u || target_height == 0u) return true;

  const auto* bound_info = renodx::utils::state::GetBoundPipelineInfo(list, pipeline_stage::pixel_shader);
  if (bound_info == nullptr || bound_info->device != dev) {
    static bool logged_pipeline_info = false;
    if (!logged_pipeline_info) {
      logged_pipeline_info = true;
      renodx::utils::log::w("fate-extra portraits: portrait pipeline information is unavailable.");
    }
    return true;
  }
  const auto original_pipeline = bound_info->pipeline;
  const auto original_generation = bound_info->generation;
  const auto original_rtv = compat->render_targets[0];
  if (dev->get_resource_view_desc(original_rtv).format != format::r16g16b16a16_float) return true;

  resource_view target_rtv = {};
  descriptor_table target_table = {};
  resource target_resource = {};
  pipeline_layout composite_layout = {};
  pipeline portrait_pipeline = {};
  pipeline composite_pipeline = {};
  {
    std::unique_lock lock(state.mutex);
    if (state.owner == nullptr) {
      state.owner = dev;
    } else if (state.owner != dev) {
      static bool logged_device = false;
      if (!logged_device) {
        logged_device = true;
        renodx::utils::log::w("fate-extra portraits: only one D3D12 device is supported.");
      }
      return true;
    }

    const auto source_it = std::ranges::find_if(state.sources, [&](const PipelineSource& source) {
      return source.owner == dev && source.original.handle == original_pipeline.handle
             && source.generation == original_generation;
    });
    if (source_it == state.sources.end()) return true;
    const auto& source = *source_it;
    auto replacement_it = std::ranges::find_if(state.replacements, [&](const ReplacementPipeline& entry) {
      return entry.owner == dev && entry.original.handle == original_pipeline.handle
             && entry.generation == original_generation && entry.scale == scale;
    });
    if (replacement_it != state.replacements.end()) {
      portrait_pipeline = replacement_it->pipeline;
    } else {
      auto* subobjects = renodx::utils::pipeline::ClonePipelineSubObjects(source.subobjects, source.subobject_count);
      if (subobjects == nullptr) {
        static bool logged_clone = false;
        if (!logged_clone) {
          logged_clone = true;
          renodx::utils::log::e("fate-extra portraits: portrait pipeline clone failed.");
        }
        return true;
      }
      if (source.pixel_index >= source.subobject_count || subobjects[source.pixel_index].type != pipeline_subobject_type::pixel_shader) {
        renodx::utils::pipeline::DestroyPipelineSubobjects(subobjects, source.subobject_count);
        return true;
      }
      const auto code = (scale == 2u ? __0x703E1A8A : __portrait_3x);
      renodx::utils::shader::AddShaderReplacement(&subobjects[source.pixel_index], code, dev->get_api());
      pipeline created = {};
      const bool created_ok = dev->create_pipeline(source.layout, source.subobject_count, subobjects, &created);
      renodx::utils::pipeline::DestroyPipelineSubobjects(subobjects, source.subobject_count);
      if (!created_ok || created.handle == 0u) {
        static bool logged_pipeline = false;
        if (!logged_pipeline) {
          logged_pipeline = true;
          renodx::utils::log::e("fate-extra portraits: portrait pipeline creation failed.");
        }
        return true;
      }
      portrait_pipeline = created;
      state.replacements.push_back({
          .owner = dev,
          .original = original_pipeline,
          .generation = original_generation,
          .scale = scale,
          .pipeline = created,
      });
    }

    if (state.completion.handle == 0u && !dev->create_fence(0u, fence_flags::none, &state.completion)) {
      static bool logged_fence = false;
      if (!logged_fence) {
        logged_fence = true;
        renodx::utils::log::e("fate-extra portraits: fence creation failed.");
      }
      return true;
    }
    if (state.composite_layout.handle == 0u) {
      const descriptor_range range = {
          .count = 1u,
          .visibility = shader_stage::pixel,
          .type = descriptor_type::texture_shader_resource_view,
      };
      const std::array<pipeline_layout_param, 2> params = {
          pipeline_layout_param(1u, &range),
          pipeline_layout_param(constant_range{
              .dx_register_index = 0u,
              .dx_register_space = 0u,
              .count = 1u,
              .visibility = shader_stage::pixel,
          }),
      };
      if (!dev->create_pipeline_layout(static_cast<uint32_t>(params.size()), params.data(), &state.composite_layout)) {
        state.composite_layout = {};
        static bool logged_layout = false;
        if (!logged_layout) {
          logged_layout = true;
          renodx::utils::log::e("fate-extra portraits: composite layout creation failed.");
        }
        return true;
      }
    }
    composite_layout = state.composite_layout;

    if (state.composite_pipeline.handle == 0u) {
      format target_format = format::r16g16b16a16_float;
      shader_desc vs = {.code = __portrait_composite_vs.data(), .code_size = __portrait_composite_vs.size()};
      shader_desc ps = {.code = __portrait_composite_ps.data(), .code_size = __portrait_composite_ps.size()};
      blend_desc blend = {};
      blend.blend_enable[0] = true;
      blend.source_color_blend_factor[0] = blend_factor::one;
      blend.dest_color_blend_factor[0] = blend_factor::source_alpha;
      blend.color_blend_op[0] = blend_op::add;
      blend.source_alpha_blend_factor[0] = blend_factor::zero;
      blend.dest_alpha_blend_factor[0] = blend_factor::source_alpha;
      blend.alpha_blend_op[0] = blend_op::add;
      rasterizer_desc raster = {};
      raster.cull_mode = cull_mode::none;
      raster.scissor_enable = true;
      raster.depth_clip_enable = false;
      depth_stencil_desc depth = {};
      depth.depth_enable = false;
      depth.depth_write_mask = false;
      depth.depth_func = compare_op::always;
      depth.stencil_enable = false;
      primitive_topology topology = primitive_topology::triangle_list;
      uint32_t vertex_count = 3u;
      const std::array<pipeline_subobject, 8> subobjects = {{
          {.type = pipeline_subobject_type::vertex_shader, .count = 1u, .data = &vs},
          {.type = pipeline_subobject_type::pixel_shader, .count = 1u, .data = &ps},
          {.type = pipeline_subobject_type::render_target_formats, .count = 1u, .data = &target_format},
          {.type = pipeline_subobject_type::max_vertex_count, .count = 1u, .data = &vertex_count},
          {.type = pipeline_subobject_type::primitive_topology, .count = 1u, .data = &topology},
          {.type = pipeline_subobject_type::blend_state, .count = 1u, .data = &blend},
          {.type = pipeline_subobject_type::rasterizer_state, .count = 1u, .data = &raster},
          {.type = pipeline_subobject_type::depth_stencil_state, .count = 1u, .data = &depth},
      }};
      pipeline created = {};
      if (!dev->create_pipeline(state.composite_layout, static_cast<uint32_t>(subobjects.size()), subobjects.data(), &created)
          || created.handle == 0u) {
        static bool logged_composite = false;
        if (!logged_composite) {
          logged_composite = true;
          renodx::utils::log::e("fate-extra portraits: composite pipeline creation failed.");
        }
        return true;
      }
      state.composite_pipeline = created;
    }
    composite_pipeline = state.composite_pipeline;

    if (state.target.texture.handle == 0u || state.target.width != target_width || state.target.height != target_height) {
      Target new_target = {};
      new_target.width = target_width;
      new_target.height = target_height;
      const resource_desc desc(
          target_width, target_height, 1u, 1u, format::r16g16b16a16_float, 1u, memory_heap::gpu_only,
          resource_usage::render_target | resource_usage::shader_resource);
      bool created_ok = dev->create_resource(desc, nullptr, resource_usage::shader_resource, &new_target.texture);
      if (created_ok) {
        created_ok = dev->create_resource_view(
            new_target.texture, resource_usage::render_target, resource_view_desc(format::r16g16b16a16_float), &new_target.rtv);
      }
      if (created_ok) {
        created_ok = dev->create_resource_view(
            new_target.texture, resource_usage::shader_resource, resource_view_desc(format::r16g16b16a16_float), &new_target.srv);
      }
      if (created_ok) {
        created_ok = dev->allocate_descriptor_table(state.composite_layout, 0u, &new_target.table);
      }
      if (created_ok) {
        const resource_view srv = new_target.srv;
        dev->update_descriptors({
            .table = new_target.table,
            .count = 1u,
            .type = descriptor_type::texture_shader_resource_view,
            .descriptors = &srv,
        });
      }
      if (!created_ok) {
        DestroyTarget(dev, new_target);
        static bool logged_target = false;
        if (!logged_target) {
          logged_target = true;
          renodx::utils::log::e("fate-extra portraits: portrait target creation failed.");
        }
        return true;
      }
      new_target.id = state.next_target_id++;
      if (state.target.texture.handle != 0u) {
        state.retired.push_back({
            .target = state.target,
            .required_present = state.present_count + 1u,
        });
      }
      state.target = new_target;
    }

    if (std::ranges::find(list_state->target_ids, state.target.id) == list_state->target_ids.end()) {
      list_state->target_ids.push_back(state.target.id);
      ++state.target.live_refs;
      list_state->has_target_refs.store(true, std::memory_order_release);
    }
    target_resource = state.target.texture;
    target_rtv = state.target.rtv;
    target_table = state.target.table;
  }

  list_state->snapshot.emplace(std::move(*snapshot));
  list_state->active = true;
  list_state->target = target_resource;
  list_state->original_rtv = original_rtv;
  list_state->table = target_table;
  list_state->portrait_pipeline = portrait_pipeline;
  list_state->composite_pipeline = composite_pipeline;
  list_state->composite_layout = composite_layout;
  list_state->scale = scale;
  list_state->original_viewport = original_viewport;
  list_state->original_scissor = original_scissor;

  const auto scale_coord = [scale](int32_t value) {
    const int64_t scaled = static_cast<int64_t>(value) * scale;
    return static_cast<int32_t>(std::clamp<int64_t>(scaled, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max()));
  };
  const float scale_float = static_cast<float>(scale);
  viewport scaled_viewport = original_viewport;
  scaled_viewport.x *= scale_float;
  scaled_viewport.y *= scale_float;
  scaled_viewport.width *= scale_float;
  scaled_viewport.height *= scale_float;
  const rect scaled_scissor = {
      .left = scale_coord(original_scissor.left),
      .top = scale_coord(original_scissor.top),
      .right = scale_coord(original_scissor.right),
      .bottom = scale_coord(original_scissor.bottom),
  };
  constexpr float clear_color[4] = {0.f, 0.f, 0.f, 1.f};
  list->barrier(target_resource, resource_usage::shader_resource, resource_usage::render_target);
  list->bind_render_targets_and_depth_stencil(1u, &target_rtv, resource_view{0u});
  list->bind_viewports(0u, 1u, &scaled_viewport);
  list->bind_scissor_rects(0u, 1u, &scaled_scissor);
  list->clear_render_target_view(target_rtv, clear_color);
  return true;
}

inline bool OnReplace(command_list* list) {
  if (list == nullptr) return false;
  const auto* list_state = list->get_private_data<CommandListState>();
  return list_state != nullptr && list_state->active;
}

inline pipeline GetReplacementPipeline(command_list* list) {
  if (list == nullptr) return {0u};
  const auto* list_state = list->get_private_data<CommandListState>();
  return (list_state != nullptr && list_state->active) ? list_state->portrait_pipeline : pipeline{0u};
}

inline void OnDrawn(command_list* list) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr || !list_state->active) return;
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Smooth portrait");
#endif
  list->barrier(list_state->target, resource_usage::render_target, resource_usage::shader_resource);
  list->bind_render_targets_and_depth_stencil(1u, &list_state->original_rtv, resource_view{0u});
  list->bind_viewports(0u, 1u, &list_state->original_viewport);
  list->bind_scissor_rects(0u, 1u, &list_state->original_scissor);
  list->bind_pipeline(pipeline_stage::all_graphics, list_state->composite_pipeline);
  list->bind_descriptor_tables(shader_stage::all_graphics, list_state->composite_layout, 0u, 1u, &list_state->table);
  const uint32_t parameters[1] = {list_state->scale};
  list->push_constants(shader_stage::all_graphics, list_state->composite_layout, 1u, 0u, 1u, parameters);
  list->draw(3u, 1u, 0u, 0u);
  if (list_state->snapshot.has_value()) list_state->snapshot->Apply();
  list_state->snapshot.reset();
  list_state->active = false;
  list_state->target = {};
  list_state->original_rtv = {};
  list_state->table = {};
  list_state->portrait_pipeline = {};
  list_state->composite_pipeline = {};
  list_state->composite_layout = {};
  list_state->scale = 0u;
}

inline void Use(DWORD fdw_reason) {
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    renodx::utils::pipeline::RegisterOnInitCallback(OnInitPipeline);
    reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
    reshade::register_event<reshade::addon_event::destroy_swapchain>(OnDestroySwapchain);
    reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::register_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
    reshade::register_event<reshade::addon_event::end_render_pass>(OnEndRenderPass);
    reshade::register_event<reshade::addon_event::execute_command_list>(OnExecute);
    reshade::register_event<reshade::addon_event::present>(OnPresent);
    reshade::register_event<reshade::addon_event::destroy_command_queue>(OnDestroyQueue);
    reshade::register_event<reshade::addon_event::destroy_device>(Destroy);
  } else if (fdw_reason == DLL_PROCESS_DETACH) {
    renodx::utils::pipeline::UnregisterOnInitCallback(OnInitPipeline);
    reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
    reshade::unregister_event<reshade::addon_event::destroy_swapchain>(OnDestroySwapchain);
    reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::unregister_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
    reshade::unregister_event<reshade::addon_event::end_render_pass>(OnEndRenderPass);
    reshade::unregister_event<reshade::addon_event::execute_command_list>(OnExecute);
    reshade::unregister_event<reshade::addon_event::present>(OnPresent);
    reshade::unregister_event<reshade::addon_event::destroy_command_queue>(OnDestroyQueue);
    reshade::unregister_event<reshade::addon_event::destroy_device>(Destroy);
    Destroy(nullptr);
  }
}

}  // namespace fate_extra::portraits
