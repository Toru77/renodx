#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <format>
#include <limits>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <embed/0x703E1A8A.h>
#include <embed/0xA8073CBB.h>
#include <embed/portrait_0xA8073CBB_3x.h>
#include <embed/portrait_3x.h>
#include <embed/portrait_composite_ps.h>
#include <embed/portrait_composite_vs.h>
#include <include/reshade.hpp>
#ifdef FATE_EXTRA_TRACY
#include "./tracy_zones.hpp"
#endif

#include "../../utils/log.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/shader.hpp"
#include "../../utils/state.hpp"
#include "./options.hpp"
#include "./shader_rules.hpp"

namespace fate_extra::portraits {

using namespace reshade::api;

inline constexpr uint32_t MAX_TARGET_SIZE = 16384u;
inline constexpr float ASPECT_TOLERANCE = 0.02f;
inline constexpr const char* SAVED_SIZE_KEY = "SmoothPortraitsSize";

struct BatchState {
  bool pending = false;
  resource target = {};
  resource original_rt_resource = {};
  resource_view original_rtv = {};
  descriptor_table table = {};
  pipeline composite_pipeline = {};
  pipeline_layout composite_layout = {};
  uint32_t scale = 0u;
  viewport original_viewport = {};
  rect original_scissor = {};
};

struct __declspec(uuid("f3a4d9c6-5b2e-4c7a-9e81-6d2f1a0b4c3e")) CommandListState {
  uint32_t render_pass_depth = 0u;
  bool portrait_viewport = false;
  bool portrait_pipeline_bound = false;
  std::atomic_bool has_target_refs = false;
  std::vector<uint64_t> target_ids;
  BatchState batch = {};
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
  uint32_t pixel_hash = 0u;
  bool requested = false;
};

struct ReplacementPipeline {
  device* owner = nullptr;
  pipeline original = {};
  uint64_t generation = 0u;
  uint32_t scale = 0u;
  pipeline pipeline = {};
  bool failed = false;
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
  std::atomic<float> swapchain_aspect{0.f};
  uint64_t next_target_id = 1u;
  bool composite_layout_failed = false;
  bool composite_pipeline_failed = false;
  bool fence_failed = false;
  std::vector<std::pair<uint32_t, uint32_t>> failed_targets;
#ifdef FATE_EXTRA_TRACY
  std::vector<uint32_t> logged_unseen_ps;
#endif
  double saved_width = 0.0;
  double saved_height = 0.0;
  bool saved_valid = false;
  double drawn_width = 0.0;
  double drawn_height = 0.0;
  bool drawn_valid = false;
  bool save_pending = false;
  uint32_t observed_scale = 0u;
  uint32_t prepare_scale = 0u;
  uint32_t prepare_target_width = 0u;
  uint32_t prepare_target_height = 0u;
  bool prepare_requested = false;
  bool worker_stop = false;
  std::condition_variable_any worker_signal;
  std::thread worker;
};
inline State state;

inline uint32_t SelectedScale() {
  const float setting = options::smooth_portraits;
  return (setting == 1.f ? 2u : (setting == 2.f ? 3u : 0u));
}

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

inline void PrepareWorkerMain() {
  for (;;) {
    device* job_owner = nullptr;
    uint32_t job_scale = 0u;
    uint32_t job_target_width = 0u;
    uint32_t job_target_height = 0u;
    std::vector<PipelineSource> job_sources;
    {
      std::unique_lock lock(state.mutex);
      state.worker_signal.wait(lock, [] { return state.worker_stop || state.prepare_requested; });
      if (state.worker_stop) return;
      state.prepare_requested = false;
      job_owner = state.owner;
      job_scale = state.prepare_scale;
      job_target_width = state.prepare_target_width;
      job_target_height = state.prepare_target_height;
      for (const auto& source : state.sources) {
        if (source.owner == job_owner && source.requested) job_sources.push_back(source);
      }
    }
    if (job_owner == nullptr || job_scale == 0u) continue;
    {
      std::shared_lock lock(state.mutex);
      if (state.composite_layout_failed || state.composite_pipeline_failed || state.fence_failed) continue;
    }
#ifdef FATE_EXTRA_TRACY
    ZoneScopedN("Prepare smooth portrait");
    std::string created;
    const auto note_created = [&created](const std::string& text) {
      if (!created.empty()) created += ", ";
      created += text;
    };
#endif
    device* const dev = job_owner;
    bool composite_ok = true;

    {
      bool need = false;
      {
        std::shared_lock lock(state.mutex);
        need = state.owner == dev && state.composite_layout.handle == 0u && !state.composite_layout_failed;
      }
      if (need) {
        const descriptor_range range = {
            .count = 1u,
            .visibility = shader_stage::pixel,
            .type = descriptor_type::texture_shader_resource_view,
        };
        const sampler_desc point_clamp = {
            .filter = filter_mode::min_mag_mip_point,
            .address_u = texture_address_mode::clamp,
            .address_v = texture_address_mode::clamp,
            .address_w = texture_address_mode::clamp,
        };
        descriptor_range_with_static_samplers sampler_range = {};
        sampler_range.count = 1u;
        sampler_range.visibility = shader_stage::pixel;
        sampler_range.type = descriptor_type::sampler;
        sampler_range.static_samplers = &point_clamp;
        const std::array<pipeline_layout_param, 3> params = {
            pipeline_layout_param(1u, &range),
            pipeline_layout_param(constant_range{
                .dx_register_index = 0u,
                .dx_register_space = 0u,
                .count = 1u,
                .visibility = shader_stage::pixel,
            }),
            pipeline_layout_param(1u, &sampler_range),
        };
        pipeline_layout created_layout = {};
        const bool created = dev->create_pipeline_layout(static_cast<uint32_t>(params.size()), params.data(), &created_layout)
                             && created_layout.handle != 0u;
        bool failed = false;
        bool discard = false;
        {
          std::unique_lock lock(state.mutex);
          if (state.owner == dev) {
            if (created) {
              if (state.composite_layout.handle == 0u) {
                state.composite_layout = created_layout;
              } else {
                discard = true;
              }
            } else if (state.composite_layout.handle == 0u) {
              state.composite_layout_failed = true;
              failed = true;
            }
          } else {
            discard = true;
          }
        }
        if (failed) {
          renodx::utils::log::e("fate-extra portraits: composite layout creation failed.");
        }
        if (discard && created_layout.handle != 0u) dev->destroy_pipeline_layout(created_layout);
        if (!created) composite_ok = false;
#ifdef FATE_EXTRA_TRACY
        if (created && !discard) note_created("composite layout");
#endif
      }
    }

    if (composite_ok) {
      bool need = false;
      pipeline_layout layout = {};
      {
        std::shared_lock lock(state.mutex);
        if (state.owner == dev && state.composite_layout.handle != 0u
            && state.composite_pipeline.handle == 0u && !state.composite_pipeline_failed) {
          layout = state.composite_layout;
          need = true;
        }
      }
      if (need) {
        format target_format = format::r16g16b16a16_float;
        shader_desc vs = {.code = __portrait_composite_vs.data(), .code_size = __portrait_composite_vs.size()};
        shader_desc ps = {.code = __portrait_composite_ps.data(), .code_size = __portrait_composite_ps.size()};
        blend_desc blend = {};
        blend.blend_enable[0] = true;
        blend.source_color_blend_factor[0] = blend_factor::one;
        blend.dest_color_blend_factor[0] = blend_factor::one_minus_source_alpha;
        blend.color_blend_op[0] = blend_op::add;
        blend.source_alpha_blend_factor[0] = blend_factor::zero;
        blend.dest_alpha_blend_factor[0] = blend_factor::one_minus_source_alpha;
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
        pipeline created_pipeline = {};
        const bool created = dev->create_pipeline(layout, static_cast<uint32_t>(subobjects.size()), subobjects.data(), &created_pipeline)
                             && created_pipeline.handle != 0u;
        bool failed = false;
        bool discard = false;
        {
          std::unique_lock lock(state.mutex);
          if (state.owner == dev) {
            if (created) {
              if (state.composite_pipeline.handle == 0u) {
                state.composite_pipeline = created_pipeline;
              } else {
                discard = true;
              }
            } else if (state.composite_pipeline.handle == 0u) {
              state.composite_pipeline_failed = true;
              failed = true;
            }
          } else {
            discard = true;
          }
        }
        if (failed) {
          renodx::utils::log::e("fate-extra portraits: composite pipeline creation failed.");
        }
        if (discard && created_pipeline.handle != 0u) dev->destroy_pipeline(created_pipeline);
        if (!created) composite_ok = false;
#ifdef FATE_EXTRA_TRACY
        if (created && !discard) note_created("composite pipeline");
#endif
      }
    }

    if (composite_ok) {
      bool need = false;
      {
        std::shared_lock lock(state.mutex);
        need = state.owner == dev && state.completion.handle == 0u && !state.fence_failed;
      }
      if (need) {
        fence created_fence = {};
        const bool created = dev->create_fence(0u, fence_flags::none, &created_fence) && created_fence.handle != 0u;
        bool failed = false;
        bool discard = false;
        {
          std::unique_lock lock(state.mutex);
          if (state.owner == dev) {
            if (created) {
              if (state.completion.handle == 0u) {
                state.completion = created_fence;
              } else {
                discard = true;
              }
            } else if (state.completion.handle == 0u) {
              state.fence_failed = true;
              failed = true;
            }
          } else {
            discard = true;
          }
        }
        if (failed) {
          renodx::utils::log::e("fate-extra portraits: fence creation failed.");
        }
        if (discard && created_fence.handle != 0u) dev->destroy_fence(created_fence);
        if (!created) composite_ok = false;
#ifdef FATE_EXTRA_TRACY
        if (created && !discard) note_created("fence");
#endif
      }
    }

    if (composite_ok) {
      for (const auto& source : job_sources) {
        bool needed = false;
        {
          std::shared_lock lock(state.mutex);
          if (state.owner == dev) {
            const bool exists = std::ranges::any_of(state.replacements, [&](const ReplacementPipeline& entry) {
              return entry.owner == dev && entry.original.handle == source.original.handle
                     && entry.generation == source.generation && entry.scale == job_scale;
            });
            needed = !exists;
          }
        }
        if (!needed) continue;
        auto* subobjects = renodx::utils::pipeline::ClonePipelineSubObjects(source.subobjects, source.subobject_count);
        if (subobjects == nullptr) {
          bool failed = false;
          {
            std::unique_lock lock(state.mutex);
            if (state.owner == dev) {
              state.replacements.push_back({
                  .owner = dev,
                  .original = source.original,
                  .generation = source.generation,
                  .scale = job_scale,
                  .pipeline = {},
                  .failed = true,
              });
              failed = true;
            }
          }
          if (failed) renodx::utils::log::e("fate-extra portraits: portrait pipeline clone failed.");
          continue;
        }
        bool valid = source.pixel_index < source.subobject_count
                     && subobjects[source.pixel_index].type == pipeline_subobject_type::pixel_shader;
        if (valid) {
          if (source.pixel_hash == shader_rules::PORTRAIT_NORMAL_HASH) {
            const auto code = (job_scale == 2u ? __0x703E1A8A : __portrait_3x);
            renodx::utils::shader::AddShaderReplacement(&subobjects[source.pixel_index], code, dev->get_api());
          } else if (source.pixel_hash == shader_rules::PORTRAIT_EFFECT_HASH) {
            const auto code = (job_scale == 2u ? __0xA8073CBB : __portrait_0xA8073CBB_3x);
            renodx::utils::shader::AddShaderReplacement(&subobjects[source.pixel_index], code, dev->get_api());
          }
#ifdef FATE_EXTRA_TRACY
          else {
            bool log_unseen = false;
            {
              std::unique_lock lock(state.mutex);
              if (state.owner == dev
                  && std::ranges::find(state.logged_unseen_ps, source.pixel_hash) == state.logged_unseen_ps.end()) {
                state.logged_unseen_ps.push_back(source.pixel_hash);
                log_unseen = true;
              }
            }
            if (log_unseen) {
              renodx::utils::log::i(std::format(
                  "fate-extra portraits: generic supersampling for Spine pixel shader 0x{:08X}.", source.pixel_hash));
            }
          }
#endif
          bool format_found = false;
          bool blend_found = false;
          for (uint32_t index = 0u; index < source.subobject_count; ++index) {
            auto& subobject = subobjects[index];
            if (subobject.type == pipeline_subobject_type::render_target_formats
                && subobject.count != 0u && subobject.data != nullptr) {
              static_cast<format*>(subobject.data)[0] = format::r8g8b8a8_unorm_srgb;
              format_found = true;
            } else if (subobject.type == pipeline_subobject_type::blend_state
                       && subobject.count == 1u && subobject.data != nullptr) {
              auto* blend = static_cast<blend_desc*>(subobject.data);
              blend->source_alpha_blend_factor[0] = blend_factor::one;
              blend->dest_alpha_blend_factor[0] = blend_factor::one_minus_source_alpha;
              blend->alpha_blend_op[0] = blend_op::add;
              blend_found = true;
            }
          }
          valid = format_found && blend_found;
        }
        pipeline created_pipeline = {};
        if (valid) {
          valid = dev->create_pipeline(source.layout, source.subobject_count, subobjects, &created_pipeline)
                  && created_pipeline.handle != 0u;
        }
        renodx::utils::pipeline::DestroyPipelineSubobjects(subobjects, source.subobject_count);
        bool failed = false;
        bool discard = false;
        {
          std::unique_lock lock(state.mutex);
          if (state.owner == dev) {
            if (valid) {
              state.replacements.push_back({
                  .owner = dev,
                  .original = source.original,
                  .generation = source.generation,
                  .scale = job_scale,
                  .pipeline = created_pipeline,
                  .failed = false,
              });
            } else {
              state.replacements.push_back({
                  .owner = dev,
                  .original = source.original,
                  .generation = source.generation,
                  .scale = job_scale,
                  .pipeline = {},
                  .failed = true,
              });
              failed = true;
            }
          } else {
            discard = true;
          }
        }
        if (failed) renodx::utils::log::e("fate-extra portraits: portrait pipeline creation failed.");
        if (discard && created_pipeline.handle != 0u) dev->destroy_pipeline(created_pipeline);
#ifdef FATE_EXTRA_TRACY
        if (valid && !discard) note_created(std::format("replacement pipeline {}x", job_scale));
#endif
      }

      if (job_target_width != 0u && job_target_height != 0u) {
        bool need = false;
        pipeline_layout layout = {};
        {
          std::shared_lock lock(state.mutex);
          if (state.owner == dev) {
            const auto failed_it = std::ranges::find(state.failed_targets, std::pair{job_target_width, job_target_height});
            need = failed_it == state.failed_targets.end()
                   && (state.target.texture.handle == 0u || state.target.width != job_target_width
                       || state.target.height != job_target_height);
            layout = state.composite_layout;
          }
        }
        if (need && layout.handle != 0u) {
          Target new_target = {};
          new_target.width = job_target_width;
          new_target.height = job_target_height;
          const resource_desc desc(
              job_target_width, job_target_height, 1u, 1u, format::r8g8b8a8_unorm_srgb, 1u, memory_heap::gpu_only,
              resource_usage::render_target | resource_usage::shader_resource);
          bool created = dev->create_resource(desc, nullptr, resource_usage::shader_resource, &new_target.texture);
          if (created) {
            created = dev->create_resource_view(
                new_target.texture, resource_usage::render_target,
                resource_view_desc(format::r8g8b8a8_unorm_srgb), &new_target.rtv);
          }
          if (created) {
            created = dev->create_resource_view(
                new_target.texture, resource_usage::shader_resource,
                resource_view_desc(format::r8g8b8a8_unorm_srgb), &new_target.srv);
          }
          if (created) {
            created = dev->allocate_descriptor_table(layout, 0u, &new_target.table);
          }
          if (created) {
            const resource_view srv = new_target.srv;
            dev->update_descriptors({
                .table = new_target.table,
                .count = 1u,
                .type = descriptor_type::texture_shader_resource_view,
                .descriptors = &srv,
            });
          }
          if (!created) {
            DestroyTarget(dev, new_target);
            bool failed = false;
            {
              std::unique_lock lock(state.mutex);
              if (state.owner == dev
                  && std::ranges::find(state.failed_targets, std::pair{job_target_width, job_target_height})
                         == state.failed_targets.end()) {
                state.failed_targets.emplace_back(job_target_width, job_target_height);
                failed = true;
              }
            }
            if (failed) renodx::utils::log::e("fate-extra portraits: portrait target creation failed.");
          } else {
            bool published = false;
            {
              std::unique_lock lock(state.mutex);
              if (state.owner == dev && state.prepare_scale != 0u
                  && state.prepare_target_width == job_target_width && state.prepare_target_height == job_target_height) {
                new_target.id = state.next_target_id++;
                if (state.target.texture.handle != 0u) {
                  state.retired.push_back({
                      .target = state.target,
                      .required_present = state.present_count + 1u,
                  });
                }
                state.target = new_target;
                published = true;
              }
            }
            if (!published) DestroyTarget(dev, new_target);
#ifdef FATE_EXTRA_TRACY
            if (published) note_created(std::format("target {}x{}", job_target_width, job_target_height));
#endif
          }
        }
      }
    }
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      const std::string text = created.empty() ? std::string("nothing") : created;
      ZoneText(text.data(), text.size());
    }
#endif
  }
}

inline void Destroy(device* source) {
  std::thread worker;
  {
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
        state.swapchain_aspect.store(0.f, std::memory_order_release);
      }
      lock.unlock();
      for (const auto& entry : removed_sources) {
        if (entry.subobjects != nullptr) {
          renodx::utils::pipeline::DestroyPipelineSubobjects(entry.subobjects, entry.subobject_count);
        }
      }
      return;
    }
    state.worker_stop = true;
    state.prepare_requested = false;
    worker = std::move(state.worker);
  }
  state.worker_signal.notify_all();
  if (worker.joinable()) worker.join();

  std::unique_lock lock(state.mutex);
  device* dev = state.owner != nullptr ? state.owner : source;
  state.owner = nullptr;
  state.chain = nullptr;
  state.chain_device = nullptr;
  state.swapchain_width = 0u;
  state.swapchain_height = 0u;
  state.swapchain_aspect.store(0.f, std::memory_order_release);
  auto queue = state.queue;
  state.queue = nullptr;
  auto completion = state.completion;
  state.completion = {};
  const auto fence_value = state.fence_value;
  state.fence_value = 0u;
  state.present_count = 0u;
  state.next_target_id = 1u;
  state.composite_layout_failed = false;
  state.composite_pipeline_failed = false;
  state.fence_failed = false;
  state.failed_targets.clear();
#ifdef FATE_EXTRA_TRACY
  state.logged_unseen_ps.clear();
#endif
  state.drawn_valid = false;
  state.save_pending = false;
  state.observed_scale = 0u;
  state.prepare_scale = 0u;
  state.prepare_target_width = 0u;
  state.prepare_target_height = 0u;
  state.worker_stop = false;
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

inline void Detach() {
  std::thread worker;
  {
    std::unique_lock lock(state.mutex);
    state.worker_stop = true;
    state.prepare_requested = false;
    worker = std::move(state.worker);
  }
  state.worker_signal.notify_all();
  // The loader lock is held during DLL_PROCESS_DETACH, so never join a thread here.
  if (worker.joinable()) worker.detach();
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
  auto* dev = queue->get_device();
  if (dev == nullptr || dev->get_api() != device_api::d3d12) return;
  std::vector<RetiredTarget> destroyed;
  bool notify = false;
  bool config_update = false;
  double saved_width = 0.0;
  double saved_height = 0.0;
  {
    std::unique_lock lock(state.mutex);
    if (state.owner == nullptr) {
      state.owner = dev;
    } else if (state.owner != dev) {
      return;
    }
    state.queue = queue;
    ++state.present_count;

    if (state.save_pending) {
      state.save_pending = false;
      if (state.drawn_valid
          && (state.drawn_width != state.saved_width || state.drawn_height != state.saved_height)) {
        state.saved_width = state.drawn_width;
        state.saved_height = state.drawn_height;
        state.saved_valid = true;
        config_update = true;
        saved_width = state.saved_width;
        saved_height = state.saved_height;
      }
    }

    const uint32_t scale = SelectedScale();
    if (scale == 0u) {
      state.observed_scale = 0u;
      if (state.target.texture.handle != 0u) {
        state.retired.push_back({
            .target = state.target,
            .required_present = state.present_count + 1u,
        });
        state.target = {};
      }
      state.prepare_requested = false;
      state.prepare_scale = 0u;
      state.prepare_target_width = 0u;
      state.prepare_target_height = 0u;
    } else if (state.present_count == 1u || scale != state.observed_scale) {
      state.observed_scale = scale;
      state.prepare_scale = scale;
      state.prepare_requested = true;
      double width = 0.0;
      double height = 0.0;
      bool have_size = false;
      if (state.drawn_valid) {
        width = state.drawn_width;
        height = state.drawn_height;
        have_size = true;
      } else if (state.saved_valid) {
        width = state.saved_width;
        height = state.saved_height;
        have_size = true;
      }
      if (have_size) {
        const double right = width * static_cast<double>(scale);
        const double bottom = height * static_cast<double>(scale);
        if (std::isfinite(right) && std::isfinite(bottom) && right > 0.0 && bottom > 0.0
            && right <= static_cast<double>(MAX_TARGET_SIZE) && bottom <= static_cast<double>(MAX_TARGET_SIZE)) {
          state.prepare_target_width = static_cast<uint32_t>(std::ceil(right));
          state.prepare_target_height = static_cast<uint32_t>(std::ceil(bottom));
        } else {
          state.prepare_target_width = 0u;
          state.prepare_target_height = 0u;
        }
      } else {
        state.prepare_target_width = 0u;
        state.prepare_target_height = 0u;
      }
      if (!state.worker.joinable() && !state.worker_stop) {
        state.worker = std::thread(PrepareWorkerMain);
      }
      notify = true;
    }

    if (!state.retired.empty()) {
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
    }
  }
  if (notify) state.worker_signal.notify_one();
  if (config_update) {
    renodx::utils::settings::WriteGlobalString(
        SAVED_SIZE_KEY, std::format("{}x{}", saved_width, saved_height));
  }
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
  state.swapchain_aspect.store(
      static_cast<float>(desc.texture.width) / static_cast<float>(desc.texture.height), std::memory_order_release);
}

inline void OnDestroySwapchain(swapchain* chain, bool) {
  if (chain == nullptr) return;
  std::unique_lock lock(state.mutex);
  if (state.chain != chain) return;
  state.chain = nullptr;
  state.chain_device = nullptr;
  state.swapchain_width = 0u;
  state.swapchain_height = 0u;
  state.swapchain_aspect.store(0.f, std::memory_order_release);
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
  list_state->portrait_viewport = false;
  list_state->portrait_pipeline_bound = false;
  list_state->batch = {};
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
  list_state->batch = {};
  list->destroy_private_data<CommandListState>();
}

inline void FlushBatch(
    command_list* list,
    CommandListState* list_state,
    std::optional<resource_usage> original_rt_current_usage,
    bool restore_state) {
  if (list == nullptr || list_state == nullptr || !list_state->batch.pending) return;
  const BatchState batch = list_state->batch;
  list_state->batch = {};
  std::optional<renodx::utils::state::CommandListSnapshot> flush_snapshot;
  if (restore_state) {
    flush_snapshot = renodx::utils::state::GetSnapshot(list);
  }
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Smooth portrait");
#endif
  if (original_rt_current_usage.has_value() && batch.original_rt_resource.handle != 0u) {
    list->barrier(batch.original_rt_resource, *original_rt_current_usage, resource_usage::render_target);
  }
  list->barrier(batch.target, resource_usage::render_target, resource_usage::shader_resource);
  list->bind_render_targets_and_depth_stencil(1u, &batch.original_rtv, resource_view{0u});
  list->bind_viewports(0u, 1u, &batch.original_viewport);
  list->bind_scissor_rects(0u, 1u, &batch.original_scissor);
  list->bind_pipeline(pipeline_stage::all_graphics, batch.composite_pipeline);
  list->bind_descriptor_tables(shader_stage::all_graphics, batch.composite_layout, 0u, 1u, &batch.table);
  const uint32_t parameters[1] = {batch.scale};
  list->push_constants(shader_stage::all_graphics, batch.composite_layout, 1u, 0u, 1u, parameters);
  list->draw(3u, 1u, 0u, 0u);
  if (original_rt_current_usage.has_value() && batch.original_rt_resource.handle != 0u) {
    list->barrier(batch.original_rt_resource, resource_usage::render_target, *original_rt_current_usage);
  }
  if (restore_state && flush_snapshot.has_value()) {
    flush_snapshot->Apply();
  }
}

inline void OnBeginRenderPass(command_list* list, uint32_t, const render_pass_render_target_desc*, const render_pass_depth_stencil_desc*) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr) return;
  FlushBatch(list, list_state, std::nullopt, true);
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
  uint32_t pixel_hash = 0u;
  for (const auto& shader : info->shader_details) {
    if (shader.stage == pipeline_stage::pixel_shader) {
      pixel_index = shader.subobject_index;
      pixel_hash = shader.shader_hash;
    }
  }
  if (pixel_index >= subobject_count
      || subobjects[pixel_index].type != pipeline_subobject_type::pixel_shader) {
    return;
  }
  const blend_desc* blend = nullptr;
  uint32_t sample_count = 1u;
  const format* rt_formats = nullptr;
  uint32_t rt_format_count = 0u;
  const depth_stencil_desc* depth = nullptr;
  for (uint32_t i = 0u; i < subobject_count; ++i) {
    if (subobjects[i].type == pipeline_subobject_type::blend_state && subobjects[i].count == 1u && subobjects[i].data != nullptr) {
      blend = static_cast<const blend_desc*>(subobjects[i].data);
    } else if (subobjects[i].type == pipeline_subobject_type::sample_count && subobjects[i].count == 1u && subobjects[i].data != nullptr) {
      sample_count = *static_cast<const uint32_t*>(subobjects[i].data);
    } else if (subobjects[i].type == pipeline_subobject_type::render_target_formats && subobjects[i].data != nullptr) {
      rt_formats = static_cast<const format*>(subobjects[i].data);
      rt_format_count = subobjects[i].count;
    } else if (subobjects[i].type == pipeline_subobject_type::depth_stencil_state && subobjects[i].count == 1u && subobjects[i].data != nullptr) {
      depth = static_cast<const depth_stencil_desc*>(subobjects[i].data);
    }
  }
  if (blend == nullptr || sample_count != 1u
      || rt_formats == nullptr || rt_format_count != 1u || rt_formats[0] != format::r16g16b16a16_float
      || (depth != nullptr && depth->depth_write_mask)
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
  pixel_hash = shader_rules::ResolvePortraitHash(pixel_hash);
  const bool known_portrait_ps =
      (pixel_hash == shader_rules::PORTRAIT_NORMAL_HASH || pixel_hash == shader_rules::PORTRAIT_EFFECT_HASH);
  auto* cloned = renodx::utils::pipeline::ClonePipelineSubObjects(subobjects, subobject_count);
  if (cloned == nullptr) return;
  bool notify = false;
  {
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
        .pixel_hash = pixel_hash,
        .requested = known_portrait_ps,
    });
    if (state.owner == nullptr) state.owner = info->device;
    const uint32_t scale = SelectedScale();
    if (known_portrait_ps && state.owner == info->device && scale != 0u) {
      if (state.prepare_scale != scale) {
        state.prepare_scale = scale;
        state.prepare_target_width = 0u;
        state.prepare_target_height = 0u;
      }
      state.prepare_requested = true;
      if (!state.worker.joinable() && !state.worker_stop) {
        state.worker = std::thread(PrepareWorkerMain);
      }
      notify = true;
    }
  }
  if (notify) state.worker_signal.notify_one();
}

inline void OnBindPipeline(command_list* list, pipeline_stage stages, pipeline handle) {
  if (list == nullptr) return;
  if ((stages & pipeline_stage::pixel_shader) != pipeline_stage::pixel_shader) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr) return;
  bool matched = false;
  if (handle.handle != 0u) {
    auto* dev = list->get_device();
    const std::shared_lock lock(state.mutex);
    matched = std::ranges::any_of(state.sources, [dev, handle](const PipelineSource& source) {
      return source.owner == dev && source.original.handle == handle.handle;
    });
  }
  list_state->portrait_pipeline_bound = matched;
}

inline void OnBindViewports(command_list* list, uint32_t first, uint32_t count, const viewport* viewports) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr) return;
  bool portrait = false;
  if (first == 0u && count == 1u && viewports != nullptr) {
    const viewport& bound_viewport = viewports[0];
    if (std::isfinite(bound_viewport.x) && std::isfinite(bound_viewport.y)
        && std::isfinite(bound_viewport.width) && std::isfinite(bound_viewport.height)
        && bound_viewport.width > 0.f && bound_viewport.height > 0.f
        && bound_viewport.x >= 0.f && bound_viewport.y >= 0.f) {
      const float swapchain_aspect = state.swapchain_aspect.load(std::memory_order_acquire);
      if (swapchain_aspect <= 0.f) {
        portrait = true;
      } else {
        const float viewport_aspect = bound_viewport.width / bound_viewport.height;
        portrait = std::fabs(viewport_aspect - swapchain_aspect) / swapchain_aspect > ASPECT_TOLERANCE;
      }
    }
  }
  list_state->portrait_viewport = portrait;
}

inline bool OnDrawIndexed(
    command_list* list,
    uint32_t index_count,
    uint32_t instance_count,
    uint32_t first_index,
    int32_t vertex_offset,
    uint32_t first_instance) {
  if (list == nullptr) return false;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr) return false;
  if (!list_state->portrait_viewport || !list_state->portrait_pipeline_bound) {
    if (list_state->batch.pending) {
      FlushBatch(list, list_state, std::nullopt, true);
    }
    return false;
  }

  const auto fallback = [&]() {
    FlushBatch(list, list_state, std::nullopt, true);
    return false;
  };

  const uint32_t scale = SelectedScale();
  if (scale == 0u) return fallback();

  auto* dev = list->get_device();
  if (dev == nullptr || dev->get_api() != device_api::d3d12) {
    static bool logged_api = false;
    if (!logged_api) {
      logged_api = true;
      renodx::utils::log::w("fate-extra portraits: device is not D3D12.");
    }
    return fallback();
  }
  if (list_state->render_pass_depth != 0u) return fallback();

  renodx::utils::state::CommandListStateCache cache;
  const auto original_rtv = renodx::utils::state::GetRenderTarget(list, 0u, &cache);
  if (original_rtv.handle == 0u) return fallback();

  const auto* bound_info = renodx::utils::state::GetBoundPipelineInfo(list, pipeline_stage::pixel_shader, &cache);
  if (bound_info == nullptr || bound_info->device != dev) return fallback();
  const auto original_pipeline = bound_info->pipeline;
  const auto original_generation = bound_info->generation;

  const auto matches_source = [dev, original_pipeline, original_generation](const PipelineSource& source) {
    return source.owner == dev && source.original.handle == original_pipeline.handle
           && source.generation == original_generation;
  };
  {
    const std::shared_lock lock(state.mutex);
    if (!std::ranges::any_of(state.sources, matches_source)) return fallback();
  }

  const auto* compat = renodx::utils::state::GetCurrentState(list);
  if (compat == nullptr) {
    static bool logged_compat = false;
    if (!logged_compat) {
      logged_compat = true;
      renodx::utils::log::w("fate-extra portraits: command list state unavailable.");
    }
    return fallback();
  }
  const auto tables_it = compat->descriptor_tables.find(shader_stage::all_graphics);
  const bool has_graphics_tables = tables_it != compat->descriptor_tables.end()
                                   && std::ranges::any_of(tables_it->second.second, [](const descriptor_table& table) {
                                        return table.handle != 0u;
                                      });
  if (compat->render_targets.size() != 1u || compat->render_targets[0].handle == 0u
      || compat->viewports.size() != 1u || compat->scissor_rects.size() != 1u
      || compat->primitive_topology == primitive_topology::undefined || !has_graphics_tables) {
    return fallback();
  }
  if (dev->get_resource_view_desc(original_rtv).format != format::r16g16b16a16_float) return fallback();
  const resource original_rt_resource = dev->get_resource_from_view(original_rtv);
  if (original_rt_resource.handle == 0u) return fallback();

  const auto original_viewport = compat->viewports[0];
  const auto original_scissor = compat->scissor_rects[0];
  if (!std::isfinite(original_viewport.x) || !std::isfinite(original_viewport.y)
      || !std::isfinite(original_viewport.width) || !std::isfinite(original_viewport.height)
      || original_viewport.width <= 0.f || original_viewport.height <= 0.f
      || original_viewport.x < 0.f || original_viewport.y < 0.f) {
    return fallback();
  }
  const float viewport_aspect = original_viewport.width / original_viewport.height;
  {
    const std::shared_lock lock(state.mutex);
    if (state.swapchain_width == 0u || state.swapchain_height == 0u) return fallback();
    const float swapchain_aspect = static_cast<float>(state.swapchain_width) / static_cast<float>(state.swapchain_height);
    if (std::fabs(viewport_aspect - swapchain_aspect) / swapchain_aspect <= ASPECT_TOLERANCE) return fallback();
  }

  const double unscaled_right = static_cast<double>(original_viewport.x) + static_cast<double>(original_viewport.width);
  const double unscaled_bottom = static_cast<double>(original_viewport.y) + static_cast<double>(original_viewport.height);
  const double right = unscaled_right * static_cast<double>(scale);
  const double bottom = unscaled_bottom * static_cast<double>(scale);
  if (!std::isfinite(right) || !std::isfinite(bottom) || right <= 0.0 || bottom <= 0.0
      || right > static_cast<double>(MAX_TARGET_SIZE) || bottom > static_cast<double>(MAX_TARGET_SIZE)) {
    static bool logged_size = false;
    if (!logged_size) {
      logged_size = true;
      renodx::utils::log::w("fate-extra portraits: portrait target size exceeds 16384.");
    }
    return fallback();
  }
  const auto target_width = static_cast<uint32_t>(std::ceil(right));
  const auto target_height = static_cast<uint32_t>(std::ceil(bottom));
  if (target_width == 0u || target_height == 0u) return fallback();

  resource_view target_rtv = {};
  descriptor_table target_table = {};
  resource target_resource = {};
  pipeline_layout composite_layout = {};
  pipeline portrait_pipeline = {};
  pipeline composite_pipeline = {};
  bool missing = false;
  bool notify = false;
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
      return fallback();
    }

    const auto source_it = std::ranges::find_if(state.sources, matches_source);
    if (source_it == state.sources.end()) return fallback();
    if (!source_it->requested) {
      source_it->requested = true;
    }

    if (!state.drawn_valid || state.drawn_width != unscaled_right || state.drawn_height != unscaled_bottom) {
      state.drawn_width = unscaled_right;
      state.drawn_height = unscaled_bottom;
      state.drawn_valid = true;
    }
    if (!state.saved_valid || state.drawn_width != state.saved_width || state.drawn_height != state.saved_height) {
      state.save_pending = true;
    }

    const auto replacement_it = std::ranges::find_if(state.replacements, [&](const ReplacementPipeline& entry) {
      return entry.owner == dev && entry.original.handle == original_pipeline.handle
             && entry.generation == original_generation && entry.scale == scale;
    });
    bool replacement_missing = false;
    bool replacement_failed = false;
    if (replacement_it != state.replacements.end()) {
      if (replacement_it->failed || replacement_it->pipeline.handle == 0u) {
        replacement_failed = true;
      } else {
        portrait_pipeline = replacement_it->pipeline;
      }
    } else {
      replacement_missing = true;
    }

    const bool composite_ready = state.composite_layout.handle != 0u && state.composite_pipeline.handle != 0u
                                 && state.completion.handle != 0u;
    const bool composite_failed = state.composite_layout_failed || state.composite_pipeline_failed
                                  || state.fence_failed;
    bool request = false;
    if (!composite_ready) {
      missing = true;
      if (!composite_failed) request = true;
    } else {
      if (replacement_missing) {
        missing = true;
        request = true;
      } else if (replacement_failed) {
        missing = true;
      }
      if (state.target.texture.handle == 0u || state.target.width != target_width || state.target.height != target_height) {
        missing = true;
        const auto failed_it = std::ranges::find(state.failed_targets, std::pair{target_width, target_height});
        if (failed_it == state.failed_targets.end()) request = true;
      }
    }

    if (!missing) {
      composite_layout = state.composite_layout;
      composite_pipeline = state.composite_pipeline;
      if (std::ranges::find(list_state->target_ids, state.target.id) == list_state->target_ids.end()) {
        list_state->target_ids.push_back(state.target.id);
        ++state.target.live_refs;
        list_state->has_target_refs.store(true, std::memory_order_release);
      }
      target_resource = state.target.texture;
      target_rtv = state.target.rtv;
      target_table = state.target.table;
    } else if (request) {
      state.prepare_scale = scale;
      state.prepare_target_width = target_width;
      state.prepare_target_height = target_height;
      state.prepare_requested = true;
      if (!state.worker.joinable() && !state.worker_stop) {
        state.worker = std::thread(PrepareWorkerMain);
      }
      notify = true;
    }
  }
  if (notify) state.worker_signal.notify_one();
  if (missing) return fallback();

  const auto snapshot = renodx::utils::state::GetSnapshot(list);
  if (!snapshot.has_value()) {
    static bool logged_snapshot = false;
    if (!logged_snapshot) {
      logged_snapshot = true;
      renodx::utils::log::w("fate-extra portraits: command list snapshot unavailable.");
    }
    return fallback();
  }

  const bool same_batch = list_state->batch.pending
                          && list_state->batch.target.handle == target_resource.handle
                          && list_state->batch.original_rtv.handle == original_rtv.handle
                          && list_state->batch.scale == scale
                          && list_state->batch.composite_pipeline.handle == composite_pipeline.handle
                          && list_state->batch.composite_layout.handle == composite_layout.handle
                          && list_state->batch.original_viewport.x == original_viewport.x
                          && list_state->batch.original_viewport.y == original_viewport.y
                          && list_state->batch.original_viewport.width == original_viewport.width
                          && list_state->batch.original_viewport.height == original_viewport.height
                          && list_state->batch.original_viewport.min_depth == original_viewport.min_depth
                          && list_state->batch.original_viewport.max_depth == original_viewport.max_depth
                          && list_state->batch.original_scissor.left == original_scissor.left
                          && list_state->batch.original_scissor.top == original_scissor.top
                          && list_state->batch.original_scissor.right == original_scissor.right
                          && list_state->batch.original_scissor.bottom == original_scissor.bottom;
  if (list_state->batch.pending && !same_batch) {
    FlushBatch(list, list_state, std::nullopt, true);
  }

  if (!same_batch) {
    list_state->batch = {
        .pending = true,
        .target = target_resource,
        .original_rt_resource = original_rt_resource,
        .original_rtv = original_rtv,
        .table = target_table,
        .composite_pipeline = composite_pipeline,
        .composite_layout = composite_layout,
        .scale = scale,
        .original_viewport = original_viewport,
        .original_scissor = original_scissor,
    };
    list->barrier(target_resource, resource_usage::shader_resource, resource_usage::render_target);
  }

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
  list->bind_render_targets_and_depth_stencil(1u, &target_rtv, resource_view{0u});
  list->bind_viewports(0u, 1u, &scaled_viewport);
  list->bind_scissor_rects(0u, 1u, &scaled_scissor);
  list->bind_pipeline(pipeline_stage::all_graphics, portrait_pipeline);
  if (!same_batch) {
    constexpr float clear_color[4] = {0.f, 0.f, 0.f, 0.f};
    list->clear_render_target_view(target_rtv, clear_color);
  }
  list->draw_indexed(index_count, instance_count, first_index, vertex_offset, first_instance);
  snapshot->Apply();
  return true;
}

inline void OnBarrier(command_list* list, uint32_t count, const resource* resources,
                      const resource_usage* old_states, const resource_usage* new_states) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr || !list_state->batch.pending
      || resources == nullptr || old_states == nullptr || new_states == nullptr) {
    return;
  }
  for (uint32_t index = 0u; index < count; ++index) {
    if (resources[index].handle == list_state->batch.original_rt_resource.handle
        && old_states[index] != new_states[index]
        && new_states[index] != resource_usage::render_target) {
      FlushBatch(list, list_state, new_states[index], true);
      return;
    }
  }
}

inline void OnBindRenderTargets(command_list* list, uint32_t count, const resource_view* rtvs, resource_view) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr || !list_state->batch.pending) return;
  if (count != 1u || rtvs == nullptr || rtvs[0].handle != list_state->batch.original_rtv.handle) {
    FlushBatch(list, list_state, std::nullopt, true);
  }
}

inline void OnCloseCommandList(command_list* list) {
  if (list == nullptr) return;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state == nullptr || !list_state->batch.pending) return;
  FlushBatch(list, list_state, std::nullopt, false);
}

inline bool FlushBeforeCommand(command_list* list) {
  if (list == nullptr) return false;
  auto* list_state = list->get_private_data<CommandListState>();
  if (list_state != nullptr && list_state->batch.pending) {
    FlushBatch(list, list_state, std::nullopt, true);
  }
  return false;
}

inline bool OnDrawFlush(command_list* list, uint32_t, uint32_t, uint32_t, uint32_t) {
  return FlushBeforeCommand(list);
}

inline bool OnIndirectFlush(command_list* list, indirect_command, resource, uint64_t, uint32_t, uint32_t) {
  return FlushBeforeCommand(list);
}

inline bool OnDispatchFlush(command_list* list, uint32_t, uint32_t, uint32_t) {
  return FlushBeforeCommand(list);
}

inline bool OnClearRenderTargetFlush(command_list* list, resource_view, const float[4], uint32_t, const rect*) {
  return FlushBeforeCommand(list);
}

inline bool OnCopyResourceFlush(command_list* list, resource, resource) {
  return FlushBeforeCommand(list);
}

inline bool OnCopyTextureRegionFlush(command_list* list, resource, uint32_t, const subresource_box*,
                                     resource, uint32_t, const subresource_box*, filter_mode) {
  return FlushBeforeCommand(list);
}

inline bool OnCopyTextureToBufferFlush(command_list* list, resource, uint32_t, const subresource_box*,
                                       resource, uint64_t, uint32_t, uint32_t) {
  return FlushBeforeCommand(list);
}

inline bool OnResolveTextureRegionFlush(command_list* list, resource, uint32_t, const subresource_box*,
                                        resource, uint32_t, uint32_t, uint32_t, uint32_t, format) {
  return FlushBeforeCommand(list);
}

inline void Use(DWORD fdw_reason) {
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    state.worker_stop = false;
    state.prepare_requested = false;
    const auto saved = renodx::utils::settings::ReadGlobalString(SAVED_SIZE_KEY);
    const auto separator_index = saved.find('x');
    if (separator_index != std::string::npos) {
      double width = 0.0;
      double height = 0.0;
      const auto* const begin = saved.data();
      const auto* const separator = begin + separator_index;
      const auto* const end = begin + saved.size();
      const auto [width_end, width_error] = std::from_chars(begin, separator, width);
      const auto [height_end, height_error] = std::from_chars(separator + 1, end, height);
      bool valid = width_error == std::errc{} && height_error == std::errc{}
                   && width_end == separator && height_end == end
                   && std::isfinite(width) && std::isfinite(height) && width > 0.0 && height > 0.0;
      const uint32_t scale = SelectedScale();
      if (valid && scale != 0u
          && (width * static_cast<double>(scale) > static_cast<double>(MAX_TARGET_SIZE)
              || height * static_cast<double>(scale) > static_cast<double>(MAX_TARGET_SIZE))) {
        valid = false;
      }
      if (valid) {
        state.saved_width = width;
        state.saved_height = height;
        state.saved_valid = true;
      }
    }
    renodx::utils::pipeline::RegisterOnInitCallback(OnInitPipeline);
    reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
    reshade::register_event<reshade::addon_event::destroy_swapchain>(OnDestroySwapchain);
    reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
    reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
    reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
    reshade::register_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
    reshade::register_event<reshade::addon_event::end_render_pass>(OnEndRenderPass);
    reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
    reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
    reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::register_event<reshade::addon_event::bind_viewports>(OnBindViewports);
    reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
    reshade::register_event<reshade::addon_event::draw>(OnDrawFlush);
    reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
    reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnIndirectFlush);
    reshade::register_event<reshade::addon_event::dispatch>(OnDispatchFlush);
    reshade::register_event<reshade::addon_event::dispatch_mesh>(OnDispatchFlush);
    reshade::register_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTargetFlush);
    reshade::register_event<reshade::addon_event::copy_resource>(OnCopyResourceFlush);
    reshade::register_event<reshade::addon_event::copy_texture_region>(OnCopyTextureRegionFlush);
    reshade::register_event<reshade::addon_event::copy_texture_to_buffer>(OnCopyTextureToBufferFlush);
    reshade::register_event<reshade::addon_event::resolve_texture_region>(OnResolveTextureRegionFlush);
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
    reshade::unregister_event<reshade::addon_event::barrier>(OnBarrier);
    reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
    reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
    reshade::unregister_event<reshade::addon_event::bind_viewports>(OnBindViewports);
    reshade::unregister_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
    reshade::unregister_event<reshade::addon_event::draw>(OnDrawFlush);
    reshade::unregister_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
    reshade::unregister_event<reshade::addon_event::draw_or_dispatch_indirect>(OnIndirectFlush);
    reshade::unregister_event<reshade::addon_event::dispatch>(OnDispatchFlush);
    reshade::unregister_event<reshade::addon_event::dispatch_mesh>(OnDispatchFlush);
    reshade::unregister_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTargetFlush);
    reshade::unregister_event<reshade::addon_event::copy_resource>(OnCopyResourceFlush);
    reshade::unregister_event<reshade::addon_event::copy_texture_region>(OnCopyTextureRegionFlush);
    reshade::unregister_event<reshade::addon_event::copy_texture_to_buffer>(OnCopyTextureToBufferFlush);
    reshade::unregister_event<reshade::addon_event::resolve_texture_region>(OnResolveTextureRegionFlush);
    reshade::unregister_event<reshade::addon_event::execute_command_list>(OnExecute);
    reshade::unregister_event<reshade::addon_event::present>(OnPresent);
    reshade::unregister_event<reshade::addon_event::destroy_command_queue>(OnDestroyQueue);
    reshade::unregister_event<reshade::addon_event::destroy_device>(Destroy);
    Detach();
  }
}

}  // namespace fate_extra::portraits
