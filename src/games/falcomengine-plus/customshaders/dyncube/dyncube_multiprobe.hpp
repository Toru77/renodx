#pragma once

// Dynamic Cubemap Tier 2 multi-probe spatial ring: host-side world-anchored probe snapshots.
//
// Each snapshot copies the six mip-0 faces of the validated history color and position cubes into one cube slot of a
// 4-cube TextureCubeArray and records the camera world position as that probe's origin. The pixel shaders sample the
// ring at t54 (color), t55 (position) and t56 (origins, xyz = world position, w = 1 valid / 0 invalid) whenever
// kDynCubeHistPosRegister is bound.
//
// Upload note: D3D11 rejects D3D11_USAGE_DYNAMIC (ReShade cpu_to_gpu) buffers as CopyResource sources, so the 64-byte
// origin table is written straight into the structured buffer with UpdateSubresource on the active command list.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

#include <include/reshade.hpp>

namespace falcom_dyncube {

inline constexpr uint32_t kProbeCount = 4u;
inline constexpr uint32_t kProbeFaces = 6u;
inline constexpr uint32_t kProbeLayers = kProbeCount * kProbeFaces;
inline constexpr uint32_t kProbeColorSrvRegister = 54u;
inline constexpr uint32_t kProbePosSrvRegister = 55u;
inline constexpr uint32_t kProbeOriginsSrvRegister = 56u;

struct DynCubeMultiProbeState {
  reshade::api::resource color_array = {};
  reshade::api::resource_view color_array_srv = {};
  reshade::api::resource pos_array = {};
  reshade::api::resource_view pos_array_srv = {};
  reshade::api::resource origins_buf = {};
  reshade::api::resource_view origins_srv = {};
  uint32_t size = 0u;
  uint32_t mip_count = 0u;
  uint32_t next_slot = 0u;
  bool has_last_origin = false;
  bool origins_dirty = false;
  float origins[kProbeCount][4] = {};  // CPU shadow of the structured buffer: xyz = origin WS, w = valid
  float last_origin[3] = {};
};

inline void UploadOrigins(reshade::api::command_list* cmd_list, DynCubeMultiProbeState* state) {
  if (cmd_list == nullptr || state == nullptr || state->origins_buf.handle == 0u) return;
  cmd_list->barrier(state->origins_buf, reshade::api::resource_usage::shader_resource,
                    reshade::api::resource_usage::copy_dest);
  cmd_list->update_buffer_region(state->origins, state->origins_buf, 0u, sizeof(state->origins));
  cmd_list->barrier(state->origins_buf, reshade::api::resource_usage::copy_dest,
                    reshade::api::resource_usage::shader_resource);
  state->origins_dirty = false;
}

inline void Reset(DynCubeMultiProbeState* state, reshade::api::command_list* cmd_list = nullptr) {
  if (state == nullptr) return;
  std::memset(state->origins, 0, sizeof(state->origins));
  state->has_last_origin = false;
  state->next_slot = 0u;
  if (state->origins_buf.handle != 0u) {
    if (cmd_list != nullptr) {
      UploadOrigins(cmd_list, state);
    } else {
      state->origins_dirty = true;
    }
  } else {
    state->origins_dirty = false;
  }
}

inline void DestroyResources(reshade::api::device* device, DynCubeMultiProbeState* state) {
  if (state == nullptr) return;
  if (device != nullptr) {
    const auto destroy_view = [device](reshade::api::resource_view& view) {
      if (view.handle == 0u) return;
      device->destroy_resource_view(view);
      view = {};
    };
    const auto destroy_resource = [device](reshade::api::resource& resource) {
      if (resource.handle == 0u) return;
      device->destroy_resource(resource);
      resource = {};
    };
    destroy_view(state->color_array_srv);
    destroy_view(state->pos_array_srv);
    destroy_view(state->origins_srv);
    destroy_resource(state->color_array);
    destroy_resource(state->pos_array);
    destroy_resource(state->origins_buf);
  }
  state->size = 0u;
  state->mip_count = 0u;
  Reset(state);
}

inline bool EnsureResources(reshade::api::device* device, DynCubeMultiProbeState* state, uint32_t cube_size,
                            uint32_t mip_count) {
  if (device == nullptr || state == nullptr || cube_size == 0u || mip_count == 0u) return false;
  if (state->size == cube_size && state->mip_count == mip_count && state->color_array.handle != 0u
      && state->color_array_srv.handle != 0u && state->pos_array.handle != 0u && state->pos_array_srv.handle != 0u
      && state->origins_buf.handle != 0u && state->origins_srv.handle != 0u) {
    return true;
  }
  DestroyResources(device, state);
  std::memset(state->origins, 0, sizeof(state->origins));

  reshade::api::resource_desc color_desc = {};
  color_desc.type = reshade::api::resource_type::texture_2d;
  color_desc.texture = {cube_size, cube_size, kProbeLayers, static_cast<uint16_t>(mip_count),
                        reshade::api::format::r16g16b16a16_float, 1u};
  color_desc.heap = reshade::api::memory_heap::gpu_only;
  color_desc.usage = reshade::api::resource_usage::copy_dest | reshade::api::resource_usage::shader_resource;
  color_desc.flags = reshade::api::resource_flags::cube_compatible;

  reshade::api::resource_desc pos_desc = {};
  pos_desc.type = reshade::api::resource_type::texture_2d;
  pos_desc.texture = {cube_size, cube_size, kProbeLayers, 1u, reshade::api::format::r16g16b16a16_float, 1u};
  pos_desc.heap = reshade::api::memory_heap::gpu_only;
  pos_desc.usage = reshade::api::resource_usage::copy_dest | reshade::api::resource_usage::shader_resource;
  pos_desc.flags = reshade::api::resource_flags::cube_compatible;

  if (!device->create_resource(color_desc, nullptr, reshade::api::resource_usage::shader_resource,
                               &state->color_array)
      || !device->create_resource(pos_desc, nullptr, reshade::api::resource_usage::shader_resource,
                                  &state->pos_array)) {
    DestroyResources(device, state);
    return false;
  }
  const reshade::api::resource_view_desc color_view(reshade::api::resource_view_type::texture_cube_array,
                                                    reshade::api::format::r16g16b16a16_float, 0u, mip_count, 0u,
                                                    kProbeLayers);
  const reshade::api::resource_view_desc pos_view(reshade::api::resource_view_type::texture_cube_array,
                                                  reshade::api::format::r16g16b16a16_float, 0u, 1u, 0u, kProbeLayers);
  if (!device->create_resource_view(state->color_array, reshade::api::resource_usage::shader_resource, color_view,
                                    &state->color_array_srv)
      || !device->create_resource_view(state->pos_array, reshade::api::resource_usage::shader_resource, pos_view,
                                       &state->pos_array_srv)) {
    DestroyResources(device, state);
    return false;
  }

  reshade::api::subresource_data origins_initial = {};
  origins_initial.data = state->origins;
  origins_initial.row_pitch = sizeof(state->origins);
  origins_initial.slice_pitch = sizeof(state->origins);
  reshade::api::resource_desc origins_desc = {};
  origins_desc.type = reshade::api::resource_type::buffer;
  origins_desc.buffer.size = sizeof(state->origins);
  origins_desc.buffer.stride = 4u * sizeof(float);
  origins_desc.heap = reshade::api::memory_heap::gpu_only;
  origins_desc.usage = reshade::api::resource_usage::copy_dest | reshade::api::resource_usage::shader_resource;
  if (!device->create_resource(origins_desc, &origins_initial, reshade::api::resource_usage::shader_resource,
                               &state->origins_buf)
      || !device->create_resource_view(
          state->origins_buf, reshade::api::resource_usage::shader_resource,
          reshade::api::resource_view_desc(reshade::api::resource_view_type::buffer, reshade::api::format::unknown, 0u,
                                           kProbeCount),
          &state->origins_srv)) {
    DestroyResources(device, state);
    return false;
  }
  state->size = cube_size;
  state->mip_count = mip_count;
  state->origins_dirty = false;
  return true;
}

inline void MaybeSnapshot(reshade::api::command_list* cmd_list, reshade::api::device* device,
                          DynCubeMultiProbeState* state, reshade::api::resource src_color,
                          reshade::api::resource src_pos, uint32_t cube_size, uint32_t mip_count,
                          const std::array<float, 3>& cam_pos_ws, float spacing, bool enabled) {
  if (!enabled || cmd_list == nullptr || device == nullptr || state == nullptr) return;
  if (src_color.handle == 0u || src_pos.handle == 0u || mip_count == 0u) return;
  if (!EnsureResources(device, state, cube_size, mip_count)) return;

  if (state->has_last_origin) {
    const float dx = cam_pos_ws[0] - state->last_origin[0];
    const float dy = cam_pos_ws[1] - state->last_origin[1];
    const float dz = cam_pos_ws[2] - state->last_origin[2];
    if (std::sqrt(dx * dx + dy * dy + dz * dz) < std::max(spacing, 2.f)) return;
  }

  const uint32_t slot = state->next_slot % kProbeCount;
  const reshade::api::subresource_box pos_box = {0, 0, 0, cube_size, cube_size, 1};
  cmd_list->barrier(src_color, reshade::api::resource_usage::shader_resource,
                    reshade::api::resource_usage::copy_source);
  cmd_list->barrier(src_pos, reshade::api::resource_usage::shader_resource,
                    reshade::api::resource_usage::copy_source);
  cmd_list->barrier(state->color_array, reshade::api::resource_usage::shader_resource,
                    reshade::api::resource_usage::copy_dest);
  cmd_list->barrier(state->pos_array, reshade::api::resource_usage::shader_resource,
                    reshade::api::resource_usage::copy_dest);
  for (uint32_t face = 0u; face < kProbeFaces; ++face) {
    const uint32_t dst_layer = slot * kProbeFaces + face;
    cmd_list->copy_texture_region(src_pos, face, &pos_box, state->pos_array, dst_layer, &pos_box,
                                  reshade::api::filter_mode::min_mag_mip_point);
    for (uint32_t mip = 0u; mip < mip_count; ++mip) {
      const uint32_t mip_size = std::max(cube_size >> mip, 1u);
      const reshade::api::subresource_box mip_box = {0, 0, 0, mip_size, mip_size, 1};
      const uint32_t src_sub = mip + face * mip_count;
      const uint32_t dst_sub = mip + dst_layer * mip_count;
      cmd_list->copy_texture_region(src_color, src_sub, &mip_box, state->color_array, dst_sub, &mip_box,
                                    reshade::api::filter_mode::min_mag_mip_point);
    }
  }
  cmd_list->barrier(src_color, reshade::api::resource_usage::copy_source,
                    reshade::api::resource_usage::shader_resource);
  cmd_list->barrier(src_pos, reshade::api::resource_usage::copy_source,
                    reshade::api::resource_usage::shader_resource);
  cmd_list->barrier(state->color_array, reshade::api::resource_usage::copy_dest,
                    reshade::api::resource_usage::shader_resource);
  cmd_list->barrier(state->pos_array, reshade::api::resource_usage::copy_dest,
                    reshade::api::resource_usage::shader_resource);

  state->origins[slot][0] = cam_pos_ws[0];
  state->origins[slot][1] = cam_pos_ws[1];
  state->origins[slot][2] = cam_pos_ws[2];
  state->origins[slot][3] = 1.f;
  UploadOrigins(cmd_list, state);

  state->last_origin[0] = cam_pos_ws[0];
  state->last_origin[1] = cam_pos_ws[1];
  state->last_origin[2] = cam_pos_ws[2];
  state->has_last_origin = true;
  state->next_slot = (slot + 1u) % kProbeCount;
}

inline void BindPixelSRVs(reshade::api::command_list* cmd_list, DynCubeMultiProbeState* state) {
  if (cmd_list == nullptr || state == nullptr) return;
  if (state->origins_dirty && state->origins_buf.handle != 0u) {
    UploadOrigins(cmd_list, state);
  }
  if (state->color_array_srv.handle != 0u) {
    cmd_list->push_descriptors(reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0}, 0,
                               reshade::api::descriptor_table_update{
                                   {}, kProbeColorSrvRegister, 0, 1,
                                   reshade::api::descriptor_type::texture_shader_resource_view,
                                   &state->color_array_srv});
  }
  if (state->pos_array_srv.handle != 0u) {
    cmd_list->push_descriptors(reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0}, 0,
                               reshade::api::descriptor_table_update{
                                   {}, kProbePosSrvRegister, 0, 1,
                                   reshade::api::descriptor_type::texture_shader_resource_view,
                                   &state->pos_array_srv});
  }
  if (state->origins_srv.handle != 0u) {
    cmd_list->push_descriptors(reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0}, 0,
                               reshade::api::descriptor_table_update{
                                   {}, kProbeOriginsSrvRegister, 0, 1,
                                   reshade::api::descriptor_type::buffer_shader_resource_view,
                                   &state->origins_srv});
  }
}

}  // namespace falcom_dyncube
