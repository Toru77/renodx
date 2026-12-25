#pragma once

// Live-addon harness for wrv_replay: compiles and executes the unmodified
// falcom_wrv::backend (and report/forward/static_cache/instance_cull) against
// wrv_replay's real D3D11 device across N frames on a dumped frame.

#include <d3d11.h>
#include <dxgi.h>

#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include "../../src/games/falcomengine-plus/customshaders/wrv/wrv_backend.hpp"

extern "C" constexpr const char* NAME = "Falcom Engine+";

namespace wrv_live {

namespace api = reshade::api;

class PrivateDataStore {
 public:
  void Get(const uint8_t guid[16], uint64_t* data) const {
    if (data == nullptr) return;
    std::array<uint8_t, 16> key = {};
    std::memcpy(key.data(), guid, 16u);
    auto it = map_.find(key);
    *data = (it != map_.end()) ? it->second : 0u;
  }

  void Set(const uint8_t guid[16], uint64_t data) {
    std::array<uint8_t, 16> key = {};
    std::memcpy(key.data(), guid, 16u);
    if (data == 0u) {
      map_.erase(key);
    } else {
      map_[key] = data;
    }
  }

 private:
  std::map<std::array<uint8_t, 16>, uint64_t> map_;
};

struct MockReShadeDevice final : public api::device {
  ID3D11Device* d3d_device = nullptr;
  PrivateDataStore private_data;

  uint64_t get_native() const override { return reinterpret_cast<uint64_t>(d3d_device); }
  void get_private_data(const uint8_t guid[16], uint64_t* data) const override { private_data.Get(guid, data); }
  void set_private_data(const uint8_t guid[16], const uint64_t data) override { private_data.Set(guid, data); }

  api::device_api get_api() const override { return api::device_api::d3d11; }
  bool check_capability(api::device_caps) const override { return true; }
  bool check_format_support(api::format, api::resource_usage) const override { return true; }
  bool create_sampler(const api::sampler_desc&, api::sampler*) override { return false; }
  void destroy_sampler(api::sampler) override {}
  bool create_resource(const api::resource_desc&, const api::subresource_data*, api::resource_usage,
                       api::resource*, void**) override { return false; }
  void destroy_resource(api::resource) override {}
  api::resource_desc get_resource_desc(api::resource res) const override {
    api::resource_desc desc = {};
    if (res.handle == 0u) return desc;
    auto* d3d_res = reinterpret_cast<ID3D11Resource*>(static_cast<uintptr_t>(res.handle));
    D3D11_RESOURCE_DIMENSION dim = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    d3d_res->GetType(&dim);
    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
      D3D11_TEXTURE2D_DESC td = {};
      static_cast<ID3D11Texture2D*>(d3d_res)->GetDesc(&td);
      desc.type = api::resource_type::texture_2d;
      desc.texture.width = td.Width;
      desc.texture.height = td.Height;
      desc.texture.depth_or_layers = static_cast<uint16_t>(td.ArraySize);
      desc.texture.levels = static_cast<uint16_t>(td.MipLevels);
      desc.texture.format = static_cast<api::format>(td.Format);
      desc.texture.samples = static_cast<uint16_t>(td.SampleDesc.Count);
    } else if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
      D3D11_BUFFER_DESC bd = {};
      static_cast<ID3D11Buffer*>(d3d_res)->GetDesc(&bd);
      desc.type = api::resource_type::buffer;
      desc.buffer.size = bd.ByteWidth;
    }
    return desc;
  }
  bool create_resource_view(api::resource, api::resource_usage, const api::resource_view_desc&,
                            api::resource_view*) override { return false; }
  void destroy_resource_view(api::resource_view) override {}
  api::resource get_resource_from_view(api::resource_view view) const override {
    if (view.handle == 0u) return {0u};
    auto* d3d_view = reinterpret_cast<ID3D11View*>(static_cast<uintptr_t>(view.handle));
    ID3D11Resource* res = nullptr;
    d3d_view->GetResource(&res);
    if (res != nullptr) res->Release();
    return {reinterpret_cast<uint64_t>(res)};
  }
  api::resource_view_desc get_resource_view_desc(api::resource_view) const override { return {}; }
  bool map_buffer_region(api::resource, uint64_t, uint64_t, api::map_access, void**) override { return false; }
  void unmap_buffer_region(api::resource) override {}
  bool map_texture_region(api::resource, uint32_t, const api::subresource_box*, api::map_access,
                          api::subresource_data*) override { return false; }
  void unmap_texture_region(api::resource, uint32_t) override {}
  void update_buffer_region(const void*, api::resource, uint64_t, uint64_t) override {}
  void update_texture_region(const api::subresource_data&, api::resource, uint32_t,
                             const api::subresource_box*) override {}
  bool create_pipeline(api::pipeline_layout, uint32_t, const api::pipeline_subobject*,
                       api::pipeline*) override { return false; }
  void destroy_pipeline(api::pipeline) override {}
  bool create_pipeline_layout(uint32_t, const api::pipeline_layout_param*,
                              api::pipeline_layout*) override { return false; }
  void destroy_pipeline_layout(api::pipeline_layout) override {}
  bool allocate_descriptor_tables(uint32_t, api::pipeline_layout, uint32_t,
                                  api::descriptor_table*) override { return false; }
  void free_descriptor_tables(uint32_t, const api::descriptor_table*) override {}
  void get_descriptor_heap_offset(api::descriptor_table, uint32_t, uint32_t,
                                  api::descriptor_heap*, uint32_t*) const override {}
  void copy_descriptor_tables(uint32_t, const api::descriptor_table_copy*) override {}
  void update_descriptor_tables(uint32_t, const api::descriptor_table_update*) override {}
  bool create_query_heap(api::query_type, uint32_t, api::query_heap*) override { return false; }
  void destroy_query_heap(api::query_heap) override {}
  bool get_query_heap_results(api::query_heap, uint32_t, uint32_t, void*, uint32_t) override { return false; }
  void set_resource_name(api::resource, const char*) override {}
  void set_resource_view_name(api::resource_view, const char*) override {}
  bool create_fence(uint64_t, api::fence_flags, api::fence*, void**) override { return false; }
  void destroy_fence(api::fence) override {}
  uint64_t get_completed_fence_value(api::fence) const override { return 0u; }
  bool wait(api::fence, uint64_t, uint64_t) override { return false; }
  bool signal(api::fence, uint64_t) override { return false; }
  bool get_property(api::device_properties, void*) const override { return false; }
  uint64_t get_resource_view_gpu_address(api::resource_view) const override { return 0u; }
  void get_acceleration_structure_size(api::acceleration_structure_type, api::acceleration_structure_build_flags,
                                       uint32_t, const api::acceleration_structure_build_input*,
                                       uint64_t*, uint64_t*, uint64_t*) const override {}
  bool get_pipeline_shader_group_handles(api::pipeline, uint32_t, uint32_t, void*) override { return false; }
};

struct MockReShadeCommandList final : public api::command_list {
  MockReShadeDevice* mock_device = nullptr;
  ID3D11DeviceContext* d3d_context = nullptr;
  PrivateDataStore private_data;

  uint64_t get_native() const override { return reinterpret_cast<uint64_t>(d3d_context); }
  void get_private_data(const uint8_t guid[16], uint64_t* data) const override { private_data.Get(guid, data); }
  void set_private_data(const uint8_t guid[16], const uint64_t data) override { private_data.Set(guid, data); }
  api::device* get_device() override { return mock_device; }

  void barrier(uint32_t, const api::resource*, const api::resource_usage*,
               const api::resource_usage*) override {}
  void begin_render_pass(uint32_t, const api::render_pass_render_target_desc*,
                         const api::render_pass_depth_stencil_desc*) override {}
  void end_render_pass() override {}
  void bind_render_targets_and_depth_stencil(uint32_t, const api::resource_view*, api::resource_view) override {}
  void bind_pipeline(api::pipeline_stage, api::pipeline) override {}
  void bind_pipeline_states(uint32_t, const api::dynamic_state*, const uint32_t*) override {}
  void bind_viewports(uint32_t, uint32_t, const api::viewport*) override {}
  void bind_scissor_rects(uint32_t, uint32_t, const api::rect*) override {}
  void push_constants(api::shader_stage, api::pipeline_layout, uint32_t, uint32_t, uint32_t,
                      const void*) override {}
  void push_descriptors(api::shader_stage, api::pipeline_layout, uint32_t,
                        const api::descriptor_table_update&) override {}
  void bind_descriptor_tables(api::shader_stage, api::pipeline_layout, uint32_t, uint32_t,
                              const api::descriptor_table*) override {}
  void bind_index_buffer(api::resource, uint64_t, uint32_t) override {}
  void bind_vertex_buffers(uint32_t, uint32_t, const api::resource*, const uint64_t*,
                           const uint32_t*) override {}
  void bind_stream_output_buffers(uint32_t, uint32_t, const api::resource*, const uint64_t*,
                                  const uint64_t*, const api::resource*, const uint64_t*) override {}
  void draw(uint32_t, uint32_t, uint32_t, uint32_t) override {}
  void draw_indexed(uint32_t, uint32_t, uint32_t, int32_t, uint32_t) override {}
  void dispatch(uint32_t, uint32_t, uint32_t) override {}
  void draw_or_dispatch_indirect(api::indirect_command, api::resource, uint64_t, uint32_t, uint32_t) override {}
  void copy_resource(api::resource, api::resource) override {}
  void copy_buffer_region(api::resource, uint64_t, api::resource, uint64_t, uint64_t) override {}
  void copy_buffer_to_texture(api::resource, uint64_t, uint32_t, uint32_t, api::resource, uint32_t,
                              const api::subresource_box*) override {}
  void copy_texture_region(api::resource, uint32_t, const api::subresource_box*, api::resource, uint32_t,
                           const api::subresource_box*, api::filter_mode) override {}
  void copy_texture_to_buffer(api::resource, uint32_t, const api::subresource_box*, api::resource, uint64_t,
                              uint32_t, uint32_t) override {}
  void resolve_texture_region(api::resource, uint32_t, const api::subresource_box*, api::resource, uint32_t,
                              uint32_t, uint32_t, uint32_t, api::format) override {}
  void clear_depth_stencil_view(api::resource_view, const float*, const uint8_t*, uint32_t,
                                const api::rect*) override {}
  void clear_render_target_view(api::resource_view, const float[4], uint32_t, const api::rect*) override {}
  void clear_unordered_access_view_uint(api::resource_view, const uint32_t[4], uint32_t,
                                        const api::rect*) override {}
  void clear_unordered_access_view_float(api::resource_view, const float[4], uint32_t,
                                         const api::rect*) override {}
  void generate_mipmaps(api::resource_view) override {}
  void begin_query(api::query_heap, api::query_type, uint32_t) override {}
  void end_query(api::query_heap, api::query_type, uint32_t) override {}
  void copy_query_heap_results(api::query_heap, api::query_type, uint32_t, uint32_t, api::resource, uint64_t,
                               uint32_t) override {}
  void begin_debug_event(const char*, const float[4]) override {}
  void end_debug_event() override {}
  void insert_debug_marker(const char*, const float[4]) override {}
  void dispatch_mesh(uint32_t, uint32_t, uint32_t) override {}
  void dispatch_rays(api::resource, uint64_t, uint64_t, api::resource, uint64_t, uint64_t, uint64_t,
                     api::resource, uint64_t, uint64_t, uint64_t, api::resource, uint64_t, uint64_t,
                     uint64_t, uint32_t, uint32_t, uint32_t) override {}
  void copy_acceleration_structure(api::resource_view, api::resource_view,
                                   api::acceleration_structure_copy_mode) override {}
  void build_acceleration_structure(api::acceleration_structure_type, api::acceleration_structure_build_flags,
                                    uint32_t, const api::acceleration_structure_build_input*, api::resource,
                                    uint64_t, api::resource_view, api::resource_view,
                                    api::acceleration_structure_build_mode) override {}
  void query_acceleration_structures(uint32_t, const api::resource_view*, api::query_heap, api::query_type,
                                     uint32_t) override {}
  void update_buffer_region(const void*, api::resource, uint64_t, uint64_t) override {}
  void update_texture_region(const api::subresource_data&, api::resource, uint32_t,
                             const api::subresource_box*) override {}
};

struct MockReShadeQueue final : public api::command_queue {
  MockReShadeDevice* mock_device = nullptr;
  MockReShadeCommandList* immediate = nullptr;
  ID3D11DeviceContext* d3d_context = nullptr;
  PrivateDataStore private_data;

  uint64_t get_native() const override { return reinterpret_cast<uint64_t>(d3d_context); }
  void get_private_data(const uint8_t guid[16], uint64_t* data) const override { private_data.Get(guid, data); }
  void set_private_data(const uint8_t guid[16], const uint64_t data) override { private_data.Set(guid, data); }
  api::device* get_device() override { return mock_device; }

  api::command_queue_type get_type() const override { return api::command_queue_type::graphics; }
  void wait_idle() const override {}
  void flush_immediate_command_list() const override {
    if (d3d_context != nullptr) d3d_context->Flush();
  }
  api::command_list* get_immediate_command_list() override { return immediate; }
  void begin_debug_event(const char*, const float[4]) override {}
  void end_debug_event() override {}
  void insert_debug_marker(const char*, const float[4]) override {}
  bool wait(api::fence, uint64_t) override { return false; }
  bool signal(api::fence, uint64_t) override { return false; }
  uint64_t get_timestamp_frequency() const override { return 0u; }
};

struct MockReShadeSwapchain final : public api::swapchain {
  MockReShadeDevice* mock_device = nullptr;
  ID3D11Texture2D* backbuffer = nullptr;
  PrivateDataStore private_data;

  uint64_t get_native() const override { return 0u; }
  void get_private_data(const uint8_t guid[16], uint64_t* data) const override { private_data.Get(guid, data); }
  void set_private_data(const uint8_t guid[16], const uint64_t data) override { private_data.Set(guid, data); }
  api::device* get_device() override { return mock_device; }

  void* get_hwnd() const override { return nullptr; }
  api::resource get_back_buffer(uint32_t) override { return {reinterpret_cast<uint64_t>(backbuffer)}; }
  uint32_t get_back_buffer_count() const override { return 1u; }
  uint32_t get_current_back_buffer_index() const override { return 0u; }
  bool check_color_space_support(api::color_space) const override { return false; }
  api::color_space get_color_space() const override { return api::color_space::srgb_nonlinear; }
};

struct LiveShaderFlags {
  float enabled = 0.f;
  float debug_view = 0.f;
  float debug_bound = 0.f;
  float gi_bound = 0.f;
  float ao_bound = 0.f;
  float ao_mode = 0.f;
  float gi_intensity = 1.f;
  float char_gi_strength = 0.75f;
  float char_ambient_replace = 0.f;
  float char_ao = 0.f;
  float ao_strength = 1.f;
  float ao_sky_weight = 0.2f;
  float probe_replace = 0.75f;
  float fill_replace = 0.8f;
  float max_reach = 0.f;
  float ao_foliage_value = 0.f;
  float spec_bound = 0.f;
  float refl_intensity = 1.f;
  float water_bound = 0.f;
  float water_insert = 1.f;
};

struct LiveHarnessState {
  bool initialized = false;
  MockReShadeDevice device;
  MockReShadeCommandList cmd_list;
  MockReShadeQueue queue;
  MockReShadeSwapchain swapchain;
  LiveShaderFlags flags;
  uint32_t last_frame_probe_swaps = 0u;
  uint32_t last_frame_probe_captures = 0u;
  uint32_t last_frame_sc_replays = 0u;
  uint32_t last_frame_ic_dispatches = 0u;
  uint32_t max_frame_idx = 0u;
  double max_cpu_ms = 0.0;
  double max_gpu_ms = 0.0;
};

inline LiveHarnessState g_live;

inline void InitLiveWrv(ID3D11Device* dev, ID3D11DeviceContext* ctx, uint32_t lighting_depth_reg = 4u) {
  if (g_live.initialized) return;
  g_live.device.d3d_device = dev;
  g_live.cmd_list.mock_device = &g_live.device;
  g_live.cmd_list.d3d_context = ctx;
  g_live.queue.mock_device = &g_live.device;
  g_live.queue.immediate = &g_live.cmd_list;
  g_live.queue.d3d_context = ctx;
  g_live.swapchain.mock_device = &g_live.device;

  // Ensure RenoDX utils shared state exists and attach command list state without needing ReShade DLL hooks.
  renodx::utils::pipeline::internal::shared.RegisterModule();
  renodx::utils::shader::internal::shared.RegisterModule();
  renodx::utils::pipeline::track_shader_hashes = true;
  if (renodx::utils::pipeline::internal::shared.data != nullptr) {
    renodx::utils::pipeline::internal::shared.data->track_shader_hashes = true;
  }
  renodx::utils::pipeline::RegisterOnInitCallback(falcom_wrv::OnInitPipeline);
  renodx::utils::state::OnInitCommandList(&g_live.cmd_list);

  // Match live Sora 2nd High preset + Reflections + Multi-Probe + Remote Probe + Static Cache + Instance Cull + Glass.
  falcom_wrv::g_quality = static_cast<float>(falcom_wrv::WrvTier::High);
  falcom_wrv::g_reflections = 1.f;
  falcom_wrv::g_refl_probe = 1.f;
  falcom_wrv::g_refl_probe_colour = 1.f;
  falcom_wrv::g_refl_ssr = 1.f;
  falcom_wrv::g_refl_forward = 1.f;  // Glass Only
  falcom_wrv::g_wrv_static_mesh_cache = 1.f;
  falcom_wrv::g_wrv_unculled_instance_capture = 1.f;
  falcom_wrv::g_wrv_multi_probe_count = 3.f;
  falcom_wrv::g_wrv_multi_probe_remote = 1.f;
  falcom_wrv::profiler::g_profiler_enabled = 1.f;
  falcom_wrv::g_log_ring.enabled.store(true, std::memory_order_relaxed);
  falcom_wrv::g_diag_enabled.store(true, std::memory_order_relaxed);

  falcom_wrv::SetLightingDepthRegister(lighting_depth_reg);
  falcom_wrv::backend::SetGameProfile(falcom_wrv::WrvGameProfile::Sora2nd);
  falcom_wrv::backend::SetShaderFlagTargets({
      .enabled = &g_live.flags.enabled,
      .debug_view = &g_live.flags.debug_view,
      .debug_bound = &g_live.flags.debug_bound,
      .gi_bound = &g_live.flags.gi_bound,
      .ao_bound = &g_live.flags.ao_bound,
      .ao_mode = &g_live.flags.ao_mode,
      .gi_intensity = &g_live.flags.gi_intensity,
      .char_gi_strength = &g_live.flags.char_gi_strength,
      .char_ambient_replace = &g_live.flags.char_ambient_replace,
      .char_ao = &g_live.flags.char_ao,
      .ao_strength = &g_live.flags.ao_strength,
      .ao_sky_weight = &g_live.flags.ao_sky_weight,
      .probe_replace = &g_live.flags.probe_replace,
      .fill_replace = &g_live.flags.fill_replace,
      .max_reach = &g_live.flags.max_reach,
      .ao_foliage_value = &g_live.flags.ao_foliage_value,
      .spec_bound = &g_live.flags.spec_bound,
      .refl_intensity = &g_live.flags.refl_intensity,
      .water_bound = &g_live.flags.water_bound,
      .water_insert = &g_live.flags.water_insert,
  });

  falcom_capture::SetDrawConsumers(falcom_capture::DrawConsumers{
      .wrv_report = falcom_wrv::OnObservedDraw,
      .wrv_backend = falcom_wrv::backend::OnObservedDraw,
  });

  g_live.initialized = true;
}

inline void RegisterLiveShader(uint32_t /*shader_id*/, bool is_vertex, bool is_pixel,
                               const std::vector<uint8_t>& dxbc, uint32_t crc32, void* native_shader,
                               bool has_forward_u7, ID3D11PixelShader** out_patched_ps = nullptr) {
  if (out_patched_ps != nullptr) *out_patched_ps = nullptr;
  if (!g_live.initialized || native_shader == nullptr || dxbc.empty()) return;
  if (!is_vertex && !is_pixel) return;

  api::shader_desc sdesc = {};
  sdesc.code = dxbc.data();
  sdesc.code_size = dxbc.size();
  api::pipeline_subobject subobj = {};
  subobj.type = is_vertex ? api::pipeline_subobject_type::vertex_shader
                          : api::pipeline_subobject_type::pixel_shader;
  subobj.count = 1u;
  subobj.data = &sdesc;

  void* effective_native = native_shader;
  bool did_patch = false;
  if (is_pixel && !has_forward_u7) {
    did_patch = falcom_world::contract::OnCreatePipelineForwardEnvPatch(&g_live.device, {}, 1u, &subobj);
    if (did_patch && g_live.device.d3d_device != nullptr && sdesc.code != nullptr && sdesc.code_size > 0u) {
      ID3D11PixelShader* patched_ps = nullptr;
      if (SUCCEEDED(g_live.device.d3d_device->CreatePixelShader(sdesc.code, sdesc.code_size, nullptr, &patched_ps))
          && patched_ps != nullptr) {
        effective_native = patched_ps;
        if (out_patched_ps != nullptr) {
          *out_patched_ps = patched_ps;
        }
      } else {
        did_patch = false;
      }
    }
  }

  const api::pipeline pipe = {reinterpret_cast<uint64_t>(effective_native)};
  renodx::utils::pipeline::OnInitPipeline(&g_live.device, {}, 1u, &subobj, pipe);
  falcom_world::contract::OnInitPipelineClassify(&g_live.device, {}, 1u, &subobj, pipe);

  // If the dumped pixel shader already contains u7 forward export, mark it as patched unconditionally
  // so it is not blocked by a prior "refused: t49 already declared" entry.
  if (is_pixel && has_forward_u7 && !did_patch) {
    auto& registry = falcom_world::contract::Registry();
    std::unique_lock lock(registry.mutex);
    registry.forward_env_patch[crc32] = "patched (dumped)";
  }
}

inline void SetLiveBoundShaders(void* vs, void* ps) {
  if (!g_live.initialized) return;
  const api::pipeline vs_pipe = {reinterpret_cast<uint64_t>(vs)};
  const api::pipeline ps_pipe = {reinterpret_cast<uint64_t>(ps)};
  renodx::utils::state::OnBindPipeline(&g_live.cmd_list, api::pipeline_stage::vertex_shader, vs_pipe,
                                       renodx::utils::pipeline::PipelineBindPoint::GRAPHICS);
  renodx::utils::state::OnBindPipeline(&g_live.cmd_list, api::pipeline_stage::pixel_shader, ps_pipe,
                                       renodx::utils::pipeline::PipelineBindPoint::GRAPHICS);
}

inline void LiveOnDispatch(uint32_t gx, uint32_t gy, uint32_t gz) {
  if (!g_live.initialized) return;
  falcom_wrv::backend::OnDispatch(&g_live.cmd_list, gx, gy, gz);
}

inline void LiveOnDraw(uint32_t vertex_count, uint32_t instance_count,
                       uint32_t first_vertex, uint32_t first_instance) {
  if (!g_live.initialized) return;
  falcom_capture::OnDraw(&g_live.cmd_list, vertex_count, instance_count, first_vertex, first_instance);
  renodx::utils::command_action::CommandContext<renodx::utils::command_action::DrawArguments> ctx = {};
  ctx.cmd_list = &g_live.cmd_list;
  ctx.arguments = {
      .vertex_count = vertex_count,
      .instance_count = instance_count,
      .first_vertex = first_vertex,
      .first_instance = first_instance,
  };
  falcom_wrv::WrvForwardDrawCallback{}.Record(ctx);
}

inline void LiveOnDrawIndexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                              int32_t vertex_offset, uint32_t first_instance) {
  if (!g_live.initialized) return;
  falcom_capture::OnDrawIndexed(&g_live.cmd_list, index_count, instance_count, first_index, vertex_offset, first_instance);
  renodx::utils::command_action::CommandContext<renodx::utils::command_action::DrawIndexedArguments> ctx = {};
  ctx.cmd_list = &g_live.cmd_list;
  ctx.arguments = {
      .index_count = index_count,
      .instance_count = instance_count,
      .first_index = first_index,
      .vertex_offset = vertex_offset,
      .first_instance = first_instance,
  };
  falcom_wrv::WrvForwardDrawCallback{}.Record(ctx);
}

inline void LiveOnLightingDraw() {
  if (!g_live.initialized) return;
  falcom_wrv::backend::OnLightingDraw(&g_live.cmd_list);
}

inline void LiveOnLightingDrawn() {
  if (!g_live.initialized) return;
  falcom_wrv::backend::OnLightingDrawn(&g_live.cmd_list);
}

inline void LiveOnTonemapCapture(ID3D11ShaderResourceView* depth_srv, ID3D11ShaderResourceView* mrt0_srv) {
  if (!g_live.initialized) return;
  const api::resource_view depth_view = {reinterpret_cast<uint64_t>(depth_srv)};
  const api::resource_view mrt0_view = {reinterpret_cast<uint64_t>(mrt0_srv)};
  const bool scene_accepted = falcom_wrv::backend::GateTonemapSceneCall(&g_live.cmd_list);
  falcom_wrv::backend::OnSkyCapture(&g_live.cmd_list, depth_view, scene_accepted);
  falcom_wrv::backend::OnSceneColourCapture(&g_live.cmd_list, scene_accepted);
  falcom_wrv::backend::OnReflectionCacheCapture(&g_live.cmd_list, depth_view, mrt0_view, scene_accepted);
  falcom_wrv::backend::OnProbeColourCapture(&g_live.cmd_list, depth_view, mrt0_view, scene_accepted);
}

inline void SetLiveFrameRenderState(uint32_t depth_w, uint32_t depth_h, bool depth_inverted,
                                    const float camera_pos[3], const float camera_back[3],
                                    const float view_proj[16], bool view_proj_valid,
                                    const float sun_dir[3], const float sun_color[3],
                                    float yaw_rad = 0.0f) {
  auto& r = falcom_wrv::internal::g_render;
  r.depth_w = depth_w;
  r.depth_h = depth_h;
  r.depth_inverted = depth_inverted;
  r.camera_pos[0] = camera_pos[0];
  r.camera_pos[1] = camera_pos[1];
  r.camera_pos[2] = camera_pos[2];
  r.camera_back[0] = camera_back[0];
  r.camera_back[1] = camera_back[1];
  r.camera_back[2] = camera_back[2];
  if (view_proj_valid) {
    std::memcpy(r.view_proj, view_proj, sizeof(r.view_proj));
  }
  if (yaw_rad != 0.0f) {
    const float c = std::cos(yaw_rad);
    const float s = std::sin(yaw_rad);
    const float bx = r.camera_back[0];
    const float bz = r.camera_back[2];
    r.camera_back[0] = bx * c + bz * s;
    r.camera_back[2] = -bx * s + bz * c;
    if (view_proj_valid) {
      const float fx = r.view_proj[12];
      const float fz = r.view_proj[14];
      r.view_proj[12] = fx * c + fz * s;
      r.view_proj[14] = -fx * s + fz * c;
    }
  }
  r.camera_valid = true;
  r.view_proj_valid = view_proj_valid;
  r.sun_dir[0] = sun_dir[0];
  r.sun_dir[1] = sun_dir[1];
  r.sun_dir[2] = sun_dir[2];
  r.sun_color[0] = sun_color[0];
  r.sun_color[1] = sun_color[1];
  r.sun_color[2] = sun_color[2];
}

inline void LiveOnPresent(ID3D11Texture2D* backbuffer = nullptr) {
  if (!g_live.initialized) return;
  g_live.swapchain.backbuffer = backbuffer;
  falcom_wrv::backend::OnPresent(&g_live.queue, &g_live.swapchain, nullptr, nullptr, 0u, nullptr);
  falcom_wrv::OnPresent(&g_live.queue, &g_live.swapchain, nullptr, nullptr, 0u, nullptr);
}

inline void LogLiveFrameStats(uint32_t frame_idx, double cpu_ms, double gpu_ms) {
  if (!g_live.initialized) return;
  const auto& st = falcom_wrv::backend::g_backend;
  const auto& fwd = falcom_wrv::g_forward;

  uint32_t sc_entries = 0u;
  uint64_t sc_replays = 0u;
  uint64_t ic_dispatches = 0u;
  uint32_t ic_src_inst = 0u;
  bool remote_active = false;
  std::array<float, 3> remote_centre = {};
  uint32_t probe_captures = 0u;
  uint32_t probe_deferred = 0u;
  uint32_t multi_slots = 0u;
  std::string probe_state;
  {
    std::shared_lock lock(falcom_wrv::g_runtime_stats.mutex);
    probe_state = falcom_wrv::g_runtime_stats.refl_probe_state;
    probe_captures = falcom_wrv::g_runtime_stats.refl_probe_frame_captures;
    probe_deferred = falcom_wrv::g_runtime_stats.refl_probe_frame_deferred;
    remote_active = falcom_wrv::g_runtime_stats.multi_probe_remote_active;
    remote_centre = falcom_wrv::g_runtime_stats.multi_probe_remote_centre;
    multi_slots = falcom_wrv::g_runtime_stats.multi_probe_active_slots;
    sc_entries = falcom_wrv::g_runtime_stats.static_mesh_cache_entries;
    sc_replays = falcom_wrv::g_runtime_stats.static_mesh_cache_replayed_probe;
    ic_dispatches = falcom_wrv::g_runtime_stats.instance_cull_dispatches;
    ic_src_inst = falcom_wrv::g_runtime_stats.instance_cull_src_instances;
  }

  const uint32_t d_swaps = st.probe_swaps - g_live.last_frame_probe_swaps;
  const uint32_t d_caps = probe_captures;
  const uint32_t d_sc_rep = static_cast<uint32_t>(sc_replays) - g_live.last_frame_sc_replays;
  const uint32_t d_ic_disp = static_cast<uint32_t>(ic_dispatches) - g_live.last_frame_ic_dispatches;
  g_live.last_frame_probe_swaps = st.probe_swaps;
  g_live.last_frame_probe_captures = probe_captures;
  g_live.last_frame_sc_replays = static_cast<uint32_t>(sc_replays);
  g_live.last_frame_ic_dispatches = static_cast<uint32_t>(ic_dispatches);

  if (cpu_ms > g_live.max_cpu_ms) {
    g_live.max_cpu_ms = cpu_ms;
    g_live.max_frame_idx = frame_idx;
  }
  if (gpu_ms > g_live.max_gpu_ms) {
    g_live.max_gpu_ms = gpu_ms;
  }

  std::cout << std::format(
      "[LIVE F{:02}] cpu={:6.2f}ms gpu={:6.2f}ms | probe={}(sw={} dsw={} fill={} cap={} def={}) "
      "multi={}(rem={} ctr=({:.1f},{:.1f},{:.1f})) | sc={}(+{}r) ic={}({}i, +{}) | fwd=({}exp/{}tr) reiss={}\n",
      frame_idx, cpu_ms, gpu_ms,
      probe_state, st.probe_swaps, d_swaps, st.probe_fill_active ? 1 : 0, d_caps, probe_deferred,
      multi_slots, remote_active ? 1 : 0, remote_centre[0], remote_centre[1], remote_centre[2],
      sc_entries, d_sc_rep, ic_dispatches, ic_src_inst, d_ic_disp,
      fwd.glass_exports, fwd.glass_traced, st.frame_reissues);
}

inline void PrintLiveFinalSummary() {
  if (!g_live.initialized) return;
  const auto& st = falcom_wrv::backend::g_backend;
  const auto& fwd = falcom_wrv::g_forward;
  std::shared_lock lock(falcom_wrv::g_runtime_stats.mutex);
  const auto& rs = falcom_wrv::g_runtime_stats;
  std::cout << "\n=== LIVE WRV FINAL SUMMARY ===\n"
            << std::format("  probe_state={} front_valid={} fill_active={} swaps={} gen={} captures={} deferred={}\n",
                           rs.refl_probe_state, st.probe_front_valid ? 1 : 0, st.probe_fill_active ? 1 : 0,
                           st.probe_swaps, rs.refl_probe_generation, rs.refl_probe_total_captures,
                           rs.refl_probe_frame_deferred)
            << std::format("  multi_slots={}/{} remote_active={} remote_centre=({:.2f}, {:.2f}, {:.2f})\n",
                           rs.multi_probe_active_slots, rs.multi_probe_slots,
                           rs.multi_probe_remote_active ? 1 : 0,
                           rs.multi_probe_remote_centre[0], rs.multi_probe_remote_centre[1],
                           rs.multi_probe_remote_centre[2])
            << std::format("  static_cache: entries={} hits={} replayed_probe={} replayed_voxel={}\n",
                           rs.static_mesh_cache_entries, rs.static_mesh_cache_hits,
                           rs.static_mesh_cache_replayed_probe, rs.static_mesh_cache_replayed_voxel)
            << std::format("  instance_cull: detected={} dispatches={} src_instances={}\n",
                           rs.instance_cull_detected, rs.instance_cull_dispatches, rs.instance_cull_src_instances)
            << std::format("  forward_glass: exports={} traced={} flush_src={} reason={}\n",
                           fwd.glass_exports, fwd.glass_traced, fwd.glass_flush_source, fwd.glass_reason)
            << std::format("  peak_frame={} max_cpu_ms={:.2f} max_gpu_ms={:.2f}\n",
                           g_live.max_frame_idx, g_live.max_cpu_ms, g_live.max_gpu_ms);
  std::cout << "\n" << falcom_wrv::profiler::BuildReportText("Sora2nd") << "\n";
}

inline uint32_t LoadWrvSettingsFile(const std::filesystem::path& settings_path) {
  std::ifstream settings_file(settings_path);
  if (!settings_file.is_open()) return 0u;

  static const std::map<std::string, float*> kFloatSettings = {
      {"wrv_tier", &falcom_wrv::g_quality},
      {"gi_enabled", &falcom_wrv::g_gi_enabled},
      {"ao_mode", &falcom_wrv::g_ao_mode},
      {"reflections", &falcom_wrv::g_reflections},
      {"refl_intensity", &falcom_wrv::g_refl_intensity},
      {"refl_roughness_scale", &falcom_wrv::g_refl_roughness_scale},
      {"refl_roughness_curve", &falcom_wrv::g_refl_roughness_curve},
      {"refl_mirror_threshold", &falcom_wrv::g_refl_mirror_threshold},
      {"refl_fallback_start", &falcom_wrv::g_refl_fallback_start},
      {"refl_fallback_width", &falcom_wrv::g_refl_fallback_width},
      {"refl_apply_surfaces", &falcom_wrv::g_refl_apply_surfaces},
      {"refl_apply_crystal", &falcom_wrv::g_refl_apply_crystal},
      {"refl_apply_planar", &falcom_wrv::g_refl_apply_planar},
      {"refl_forward", &falcom_wrv::g_refl_forward},
      {"refl_forward_intensity", &falcom_wrv::g_refl_forward_intensity},
      {"refl_forward_roughness", &falcom_wrv::g_refl_forward_roughness},
      {"refl_forward_glass_opacity", &falcom_wrv::g_refl_forward_glass_opacity},
      {"refl_forward_glass_roughness", &falcom_wrv::g_refl_forward_glass_roughness},
      {"refl_forward_blur", &falcom_wrv::g_refl_forward_blur},
      {"refl_forward_temporal", &falcom_wrv::g_refl_forward_temporal},
      {"refl_forward_sky_miss", &falcom_wrv::g_refl_forward_sky_miss},
      {"refl_forward_ssr", &falcom_wrv::g_refl_forward_ssr},
      {"refl_forward_max_draws", &falcom_wrv::g_refl_forward_max_draws},
      {"refl_forward_half_res", &falcom_wrv::g_refl_forward_half_res},
      {"refl_miss_fallback", &falcom_wrv::g_refl_miss_fallback},
      {"refl_miss_strength", &falcom_wrv::g_refl_miss_strength},
      {"refl_trace_resolution", &falcom_wrv::g_refl_trace_resolution},
      {"refl_temporal_strength", &falcom_wrv::g_refl_temporal_strength},
      {"refl_temporal_clamp", &falcom_wrv::g_refl_temporal_clamp},
      {"refl_mirror_sharpness", &falcom_wrv::g_refl_mirror_sharpness},
      {"refl_denoiser", &falcom_wrv::g_refl_denoiser},
      {"refl_hit_reprojection", &falcom_wrv::g_refl_hit_reprojection},
      {"refl_spatial_radius", &falcom_wrv::g_refl_spatial_radius},
      {"refl_blur_pass", &falcom_wrv::g_refl_blur_pass},
      {"refl_ssr", &falcom_wrv::g_refl_ssr},
      {"refl_ssr_colour_source", &falcom_wrv::g_refl_ssr_colour_source},
      {"refl_ssr_max_intersections", &falcom_wrv::g_refl_ssr_max_intersections},
      {"refl_ssr_most_detailed_mip", &falcom_wrv::g_refl_ssr_most_detailed_mip},
      {"refl_ssr_depth_thickness", &falcom_wrv::g_refl_ssr_depth_thickness},
      {"refl_ssr_occluded_hits", &falcom_wrv::g_refl_ssr_occluded_hits},
      {"refl_ssr_max_ray_length", &falcom_wrv::g_refl_ssr_max_ray_length},
      {"refl_ssr_roughness_cutoff", &falcom_wrv::g_refl_ssr_roughness_cutoff},
      {"refl_ssr_roughness_fade", &falcom_wrv::g_refl_ssr_roughness_fade},
      {"refl_ssr_rays_per_quad", &falcom_wrv::g_refl_ssr_rays_per_quad},
      {"refl_ssr_ray_mode", &falcom_wrv::g_refl_ssr_ray_mode},
      {"refl_ssr_roughness_blur", &falcom_wrv::g_refl_ssr_roughness_blur},
      {"refl_ssr_variance_guided", &falcom_wrv::g_refl_ssr_variance_guided},
      {"refl_ssr_variance_threshold", &falcom_wrv::g_refl_ssr_variance_threshold},
      {"refl_ssr_edge_fade", &falcom_wrv::g_refl_ssr_edge_fade},
      {"refl_ssr_grazing_start", &falcom_wrv::g_refl_ssr_grazing_start},
      {"refl_ssr_grazing_end", &falcom_wrv::g_refl_ssr_grazing_end},
      {"refl_ssr_confidence_strength", &falcom_wrv::g_refl_ssr_confidence_strength},
      {"refl_cache", &falcom_wrv::g_refl_cache},
      {"refl_cache_size", &falcom_wrv::g_refl_cache_size},
      {"refl_cache_strength", &falcom_wrv::g_refl_cache_strength},
      {"refl_cache_tolerance", &falcom_wrv::g_refl_cache_tolerance},
      {"refl_cache_response", &falcom_wrv::g_refl_cache_response},
      {"refl_apply_water", &falcom_wrv::g_refl_apply_water},
      {"refl_water_intensity", &falcom_wrv::g_refl_water_intensity},
      {"refl_water_roughness", &falcom_wrv::g_refl_water_roughness},
      {"refl_water_roughness_value", &falcom_wrv::g_refl_water_roughness_value},
      {"refl_water_confidence", &falcom_wrv::g_refl_water_confidence},
      {"refl_water_occluded_fill", &falcom_wrv::g_refl_water_occluded_fill},
      {"refl_water_temporal", &falcom_wrv::g_refl_water_temporal},
      {"refl_water_colour_source", &falcom_wrv::g_refl_water_colour_source},
      {"refl_water_edge_fade", &falcom_wrv::g_refl_water_edge_fade},
      {"refl_water_insert", &falcom_wrv::g_refl_water_insert},
      {"refl_water_wave_strength", &falcom_wrv::g_refl_water_wave_strength},
      {"refl_water_edge_feather", &falcom_wrv::g_refl_water_edge_feather},
      {"refl_probe", &falcom_wrv::g_refl_probe},
      {"refl_probe_resolution", &falcom_wrv::g_refl_probe_resolution},
      {"refl_probe_range", &falcom_wrv::g_refl_probe_range},
      {"refl_probe_reanchor", &falcom_wrv::g_refl_probe_reanchor},
      {"refl_probe_budget", &falcom_wrv::g_refl_probe_budget},
      {"refl_probe_refresh_interval", &falcom_wrv::g_refl_probe_refresh_interval},
      {"refl_probe_rotate_angle", &falcom_wrv::g_refl_probe_rotate_angle},
      {"refl_probe_brightness", &falcom_wrv::g_refl_probe_brightness},
      {"refl_probe_steps", &falcom_wrv::g_refl_probe_steps},
      {"refl_probe_thickness", &falcom_wrv::g_refl_probe_thickness},
      {"refl_probe_colour", &falcom_wrv::g_refl_probe_colour},
      {"refl_probe_blur", &falcom_wrv::g_refl_probe_blur},
      {"refl_probe_hole_fill", &falcom_wrv::g_refl_probe_hole_fill},
      {"refl_probe_height", &falcom_wrv::g_refl_probe_height},
      {"refl_probe_global_t17", &falcom_wrv::g_refl_probe_global_t17},
      {"refl_probe_global_t17_strength", &falcom_wrv::g_refl_probe_global_t17_strength},
      {"wrv_static_mesh_cache", &falcom_wrv::g_wrv_static_mesh_cache},
      {"wrv_static_mesh_cache_max", &falcom_wrv::g_wrv_static_mesh_cache_max},
      {"wrv_unculled_instance_capture", &falcom_wrv::g_wrv_unculled_instance_capture},
      {"wrv_multi_probe_count", &falcom_wrv::g_wrv_multi_probe_count},
      {"wrv_multi_probe_spacing", &falcom_wrv::g_wrv_multi_probe_spacing},
      {"wrv_multi_probe_remote", &falcom_wrv::g_wrv_multi_probe_remote},
      {"gi_quality", &falcom_wrv::g_gi_quality},
      {"gi_sh_resolution", &falcom_wrv::g_gi_sh_resolution},
      {"gi_temporal", &falcom_wrv::g_gi_temporal},
      {"gi_sh_isfast", &falcom_wrv::g_gi_sh_isfast},
      {"gi_intensity", &falcom_wrv::g_gi_intensity},
      {"gi_cone_aperture_scale", &falcom_wrv::g_gi_cone_aperture_scale},
      {"gi_max_distance", &falcom_wrv::g_gi_max_distance},
      {"gi_sh_packing", &falcom_wrv::g_gi_sh_packing},
      {"gi_downsample_mode", &falcom_wrv::g_gi_downsample_mode},
      {"gi_upscale_normal_power", &falcom_wrv::g_gi_upscale_normal_power},
      {"gi_upscale_depth_epsilon", &falcom_wrv::g_gi_upscale_depth_epsilon},
      {"gi_sh_deringing", &falcom_wrv::g_gi_sh_deringing},
      {"gi_sh_calibration", &falcom_wrv::g_gi_sh_calibration},
      {"gi_svgf_history", &falcom_wrv::g_gi_svgf_history},
      {"gi_svgf_history_length", &falcom_wrv::g_gi_svgf_history_length},
      {"gi_svgf_depth_reject", &falcom_wrv::g_gi_svgf_depth_reject},
      {"gi_svgf_normal_reject", &falcom_wrv::g_gi_svgf_normal_reject},
      {"ao_quality", &falcom_wrv::g_ao_quality},
      {"ao_resolution", &falcom_wrv::g_ao_resolution},
      {"ao_strength", &falcom_wrv::g_ao_strength},
      {"ao_radius", &falcom_wrv::g_ao_radius},
      {"ao_detail", &falcom_wrv::g_ao_detail},
      {"ao_detail_radius", &falcom_wrv::g_ao_detail_radius},
      {"ao_falloff_power", &falcom_wrv::g_ao_falloff_power},
      {"ao_cone_aperture_scale", &falcom_wrv::g_ao_cone_aperture_scale},
      {"ao_isfast", &falcom_wrv::g_ao_isfast},
      {"ao_exclude_foliage", &falcom_wrv::g_ao_exclude_foliage},
      {"ao_foliage_value", &falcom_wrv::g_ao_foliage_value},
      {"ao_sky_weight", &falcom_wrv::g_ao_sky_weight},
      {"ao_denoise_spatial_enabled", &falcom_wrv::g_ao_denoise_spatial_enabled},
      {"ao_svgf_history", &falcom_wrv::g_ao_svgf_history},
      {"ao_svgf_iterations", &falcom_wrv::g_ao_svgf_iterations},
      {"ao_denoise_depth_sigma", &falcom_wrv::g_ao_denoise_depth_sigma},
      {"ao_denoise_normal_power", &falcom_wrv::g_ao_denoise_normal_power},
      {"ao_denoise_history_length", &falcom_wrv::g_ao_denoise_history_length},
      {"ao_denoise_depth_reject", &falcom_wrv::g_ao_denoise_depth_reject},
      {"ao_denoise_normal_reject", &falcom_wrv::g_ao_denoise_normal_reject},
  };

  auto trim_local = [](std::string_view sv) -> std::string {
    size_t start = 0u;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) ++start;
    size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1u]))) --end;
    return std::string(sv.substr(start, end - start));
  };

  std::string line;
  uint32_t loaded_count = 0u;
  while (std::getline(settings_file, line)) {
    const size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = trim_local(line.substr(0u, eq));
    const std::string val_str = trim_local(line.substr(eq + 1u));
    if (key.empty() || val_str.empty() || key[0] == '#') continue;
    char* end_ptr = nullptr;
    const float val = std::strtof(val_str.c_str(), &end_ptr);
    if (end_ptr == val_str.c_str() || !std::isfinite(val)) continue;
    if (const auto it = kFloatSettings.find(key); it != kFloatSettings.end()) {
      *(it->second) = val;
      ++loaded_count;
    }
  }
  return loaded_count;
}

}  // namespace wrv_live
