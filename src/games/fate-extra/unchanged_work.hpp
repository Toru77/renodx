#pragma once

#ifdef FATE_EXTRA_TRACY

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./profiling.hpp"

namespace fate_extra::unchanged_work {

struct Array {
  const void* data = nullptr;
  int32_t count = 0;
  int32_t capacity = 0;
};

using UpdateTransform = void(__fastcall*)(
    void* scene, const uint8_t* proxy, const uint8_t* world_bounds, const uint8_t* local_bounds,
    const uint8_t* local_to_world, const uint8_t* attachment_position, const void* previous_transform);
using UpdateBoneData = bool(__fastcall*)(
    uint8_t* shader_data, void* command_list, const Array* reference_to_local, const Array* bone_map,
    uint32_t revision, bool previous, int32_t feature_level, bool no_deferral);
using UpdateDynamicData = void(__fastcall*)(
    void* mesh_object, void* skin_cache, void* command_list, void* dynamic_data, void* scene,
    uint32_t frame_number, uint32_t revision, void* external_access_queue);
using GetMeshElements = void(__fastcall*)(
    const uint8_t* proxy, const void* views, const void* view_family, bool selectable,
    uint32_t visibility_map, void* collector);
using CreateTileBuffer = void(__fastcall*)(uint8_t* scene_targets, void* command_list);

struct BoneSlot {
  bool valid = false;
  uint64_t hash_low = 0u;
  uint64_t hash_high = 0u;
};

struct BoneState {
  std::array<BoneSlot, 2> slots = {};
  int32_t last_slot = -1;
};

struct MeshState {
  bool drawn = false;
  uint64_t bone_uploads = 0u;
};

struct TileSize {
  int32_t x = 0;
  int32_t y = 0;
};

struct State {
  std::mutex mutex;
  UpdateTransform update_transform = nullptr;
  UpdateBoneData update_bone_data = nullptr;
  UpdateDynamicData update_dynamic_data = nullptr;
  GetMeshElements get_mesh_elements = nullptr;
  CreateTileBuffer create_tile_buffer = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool cleared = true;
  std::unordered_map<uint64_t, BoneState> bones;
  std::unordered_map<uint64_t, MeshState> meshes;
  std::unordered_map<uint64_t, TileSize> tiles;
};
inline State state;

inline thread_local uint64_t mesh_bone_uploads = 0u;

inline constexpr std::array<int, 21> UPDATE_TRANSFORM_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x50, 0x10, 0x55, 0x41, 0x57, 0x48,
    0x8D, 0x68, 0xC8, 0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00,
};

inline constexpr std::array<int, 19> UPDATE_BONE_DATA_PATTERN = {
    0x4C, 0x89, 0x44, 0x24, 0x18, 0x55, 0x53, 0x57, 0x41, 0x54,
    0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8B, 0xEC,
};

inline constexpr std::array<int, 22> UPDATE_DYNAMIC_DATA_PATTERN = {
    0x48, 0x8B, 0xC4, 0x53, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56,
    0x48, 0x83, 0xEC, 0x40, 0x80, 0xB9, 0x41, 0x01, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 18> GET_MESH_ELEMENTS_PATTERN = {
    0x44, 0x88, 0x4C, 0x24, 0x20, 0x53, 0x56, 0x41, 0x55,
    0x41, 0x56, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 16> CREATE_TILE_BUFFER_PATTERN = {
    0x40, 0x55, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1,
};

inline bool PrepareHook() {
  if (options::count_unchanged_work != 0.f) {
    return true;
  }
  const std::unique_lock lock(state.mutex);
  if (!state.cleared) {
    state.bones.clear();
    state.meshes.clear();
    state.tiles.clear();
    state.cleared = true;
  }
  return false;
}

inline void __fastcall HookUpdateTransform(
    void* scene, const uint8_t* proxy, const uint8_t* world_bounds, const uint8_t* local_bounds,
    const uint8_t* local_to_world, const uint8_t* attachment_position, const void* previous_transform) {
  if (!PrepareHook()) {
    state.update_transform(
        scene, proxy, world_bounds, local_bounds, local_to_world, attachment_position, previous_transform);
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  const bool local_to_world_equal = std::memcmp(local_to_world, proxy + 0x90, 64u) == 0;
  const bool world_bounds_equal = std::memcmp(world_bounds, proxy + 0xD0, 28u) == 0;
  const bool local_bounds_equal = std::memcmp(local_bounds, proxy + 0xEC, 28u) == 0;
  const bool attachment_equal = std::memcmp(attachment_position, proxy + 0x108, 12u) == 0;
  const bool identical = local_to_world_equal && world_bounds_equal && local_bounds_equal && attachment_equal;
  const bool same_place = local_to_world_equal && attachment_equal
                          && (!world_bounds_equal || !local_bounds_equal);
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  state.update_transform(
      scene, proxy, world_bounds, local_bounds, local_to_world, attachment_position, previous_transform);
  const std::unique_lock lock(profiling::frame_stats.mutex);
  auto& values = profiling::frame_stats.values;
  values.object_updates += 1u;
  if (identical) {
    values.object_updates_identical += 1u;
  }
  if (same_place) {
    values.object_updates_same_place += 1u;
  }
  values.unchanged_work_count_ms += elapsed_ms;
}

inline bool __fastcall HookUpdateBoneData(
    uint8_t* shader_data, void* command_list, const Array* reference_to_local, const Array* bone_map,
    uint32_t revision, bool previous, int32_t feature_level, bool no_deferral) {
  if (!PrepareHook()) {
    return state.update_bone_data(
        shader_data, command_list, reference_to_local, bone_map, revision, previous, feature_level, no_deferral);
  }
  const auto pre_start = std::chrono::steady_clock::now();
  const int32_t count = bone_map != nullptr ? bone_map->count : 0;
  bool hash_valid = bone_map != nullptr && reference_to_local != nullptr;
  if (hash_valid && count > 0 && (bone_map->data == nullptr || reference_to_local->data == nullptr)) {
    hash_valid = false;
  }
  uint64_t hash_low = 0x243F6A8885A308D3ULL ^ static_cast<uint64_t>(static_cast<uint32_t>(count));
  uint64_t hash_high = 0x13198A2E03707344ULL
                       ^ (static_cast<uint64_t>(static_cast<uint32_t>(count)) * 0x9E3779B97F4A7C15ULL);
  if (hash_valid) {
    const auto* const bone_indices = static_cast<const uint16_t*>(bone_map->data);
    const auto* const matrices = static_cast<const uint8_t*>(reference_to_local->data);
    for (int32_t i = 0; i < count; ++i) {
      const uint16_t bone = bone_indices[i];
      if (static_cast<int32_t>(bone) >= reference_to_local->count) {
        hash_valid = false;
        break;
      }
      const uint8_t* const matrix = matrices + static_cast<std::size_t>(bone) * 64u;
      for (std::size_t lane = 0u; lane < 64u; lane += 16u) {
        uint64_t low = 0u;
        uint64_t high = 0u;
        std::memcpy(&low, matrix + lane, sizeof(low));
        std::memcpy(&high, matrix + lane + 8u, sizeof(high));
        hash_low = (hash_low ^ low) * 0x9E3779B97F4A7C15ULL;
        hash_high = (hash_high ^ high) * 0xC2B2AE3D27D4EB4FULL;
      }
    }
  }
  const auto pre_end = std::chrono::steady_clock::now();
  if (!hash_valid) {
    return state.update_bone_data(
        shader_data, command_list, reference_to_local, bone_map, revision, previous, feature_level, no_deferral);
  }
  const bool result = state.update_bone_data(
      shader_data, command_list, reference_to_local, bone_map, revision, previous, feature_level, no_deferral);
  const auto post_start = std::chrono::steady_clock::now();
  bool same_last = false;
  bool same_both = false;
  if (shader_data != nullptr) {
    uint32_t index = 0u;
    uint32_t previous_revision = 0u;
    uint32_t current_revision = 0u;
    std::memcpy(&index, shader_data + 0x30, sizeof(index));
    std::memcpy(&previous_revision, shader_data + 0x34, sizeof(previous_revision));
    std::memcpy(&current_revision, shader_data + 0x38, sizeof(current_revision));
    const uint32_t slot =
        index ^ ((((current_revision - previous_revision) <= 1u) && previous) ? 1u : 0u);
    const std::unique_lock lock(state.mutex);
    state.cleared = false;
    const auto it = state.bones.find(reinterpret_cast<uint64_t>(shader_data));
    if (it != state.bones.end()) {
      auto& entry = it->second;
      if (entry.last_slot >= 0 && entry.last_slot < 2) {
        const auto& last = entry.slots[static_cast<std::size_t>(entry.last_slot)];
        same_last = last.valid && last.hash_low == hash_low && last.hash_high == hash_high;
      }
      same_both = entry.slots[0].valid && entry.slots[1].valid
                  && entry.slots[0].hash_low == hash_low && entry.slots[0].hash_high == hash_high
                  && entry.slots[1].hash_low == hash_low && entry.slots[1].hash_high == hash_high;
      if (slot <= 1u) {
        entry.slots[slot] = {.valid = true, .hash_low = hash_low, .hash_high = hash_high};
        entry.last_slot = static_cast<int32_t>(slot);
      } else {
        state.bones.erase(it);
      }
    } else if (slot <= 1u) {
      BoneState entry = {};
      entry.slots[slot] = {.valid = true, .hash_low = hash_low, .hash_high = hash_high};
      entry.last_slot = static_cast<int32_t>(slot);
      state.bones[reinterpret_cast<uint64_t>(shader_data)] = entry;
    }
    if (state.bones.size() > 65536u) {
      state.bones.clear();
    }
  }
  if (count > 0) {
    ++mesh_bone_uploads;
  }
  const auto post_end = std::chrono::steady_clock::now();
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(pre_end - pre_start).count()
      + std::chrono::duration<double, std::milli>(post_end - post_start).count();
  {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    auto& values = profiling::frame_stats.values;
    if (count > 0) {
      values.bone_uploads += 1u;
      if (same_last) {
        values.bone_uploads_same_as_last += 1u;
      }
      if (same_both) {
        values.bone_uploads_same_as_both += 1u;
        values.bones_same_as_both += static_cast<uint64_t>(count);
      }
    }
    values.unchanged_work_count_ms += elapsed_ms;
  }
  return result;
}

inline void __fastcall HookUpdateDynamicData(
    void* mesh_object, void* skin_cache, void* command_list, void* dynamic_data, void* scene,
    uint32_t frame_number, uint32_t revision, void* external_access_queue) {
  if (!PrepareHook()) {
    state.update_dynamic_data(
        mesh_object, skin_cache, command_list, dynamic_data, scene, frame_number, revision,
        external_access_queue);
    return;
  }
  const auto pre_start = std::chrono::steady_clock::now();
  bool not_drawn = false;
  uint64_t not_drawn_uploads = 0u;
  if (mesh_object != nullptr) {
    const std::unique_lock lock(state.mutex);
    state.cleared = false;
    const auto it = state.meshes.find(reinterpret_cast<uint64_t>(mesh_object));
    if (it != state.meshes.end() && !it->second.drawn) {
      not_drawn = true;
      not_drawn_uploads = it->second.bone_uploads;
    }
  }
  const auto pre_end = std::chrono::steady_clock::now();
  const uint64_t previous_uploads = mesh_bone_uploads;
  mesh_bone_uploads = 0u;
  state.update_dynamic_data(
      mesh_object, skin_cache, command_list, dynamic_data, scene, frame_number, revision,
      external_access_queue);
  const uint64_t uploads = mesh_bone_uploads;
  mesh_bone_uploads = previous_uploads;
  const auto post_start = std::chrono::steady_clock::now();
  if (mesh_object != nullptr) {
    const std::unique_lock lock(state.mutex);
    state.cleared = false;
    state.meshes[reinterpret_cast<uint64_t>(mesh_object)] = {
        .drawn = false,
        .bone_uploads = uploads,
    };
    if (state.meshes.size() > 65536u) {
      state.meshes.clear();
    }
  }
  const auto post_end = std::chrono::steady_clock::now();
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(pre_end - pre_start).count()
      + std::chrono::duration<double, std::milli>(post_end - post_start).count();
  const std::unique_lock lock(profiling::frame_stats.mutex);
  auto& values = profiling::frame_stats.values;
  values.skinned_mesh_updates += 1u;
  if (not_drawn) {
    values.skinned_mesh_updates_not_drawn += 1u;
    values.bone_uploads_not_drawn += not_drawn_uploads;
  }
  values.unchanged_work_count_ms += elapsed_ms;
}

inline void __fastcall HookGetMeshElements(
    const uint8_t* proxy, const void* views, const void* view_family, bool selectable,
    uint32_t visibility_map, void* collector) {
  if (!PrepareHook()) {
    state.get_mesh_elements(proxy, views, view_family, selectable, visibility_map, collector);
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  void* mesh_object = nullptr;
  std::memcpy(&mesh_object, proxy + 0x1C8, sizeof(mesh_object));
  if (mesh_object != nullptr) {
    const std::unique_lock lock(state.mutex);
    state.cleared = false;
    const auto it = state.meshes.find(reinterpret_cast<uint64_t>(mesh_object));
    if (it != state.meshes.end()) {
      it->second.drawn = true;
    }
  }
  const double elapsed_ms = std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now() - start).count();
  state.get_mesh_elements(proxy, views, view_family, selectable, visibility_map, collector);
  const std::unique_lock lock(profiling::frame_stats.mutex);
  profiling::frame_stats.values.unchanged_work_count_ms += elapsed_ms;
}

inline void __fastcall HookCreateTileBuffer(uint8_t* scene_targets, void* command_list) {
  if (!PrepareHook()) {
    state.create_tile_buffer(scene_targets, command_list);
    return;
  }
  const auto pre_start = std::chrono::steady_clock::now();
  void* before = nullptr;
  std::memcpy(&before, scene_targets + 0x178, sizeof(before));
  const auto pre_end = std::chrono::steady_clock::now();
  state.create_tile_buffer(scene_targets, command_list);
  const auto post_start = std::chrono::steady_clock::now();
  bool created = false;
  bool same_size = false;
  void* after = nullptr;
  std::memcpy(&after, scene_targets + 0x178, sizeof(after));
  if (after != before) {
    created = true;
    TileSize size = {};
    std::memcpy(&size.x, scene_targets + 0x1B8, sizeof(size.x));
    std::memcpy(&size.y, scene_targets + 0x1BC, sizeof(size.y));
    const std::unique_lock lock(state.mutex);
    state.cleared = false;
    const auto it = state.tiles.find(reinterpret_cast<uint64_t>(scene_targets));
    if (it != state.tiles.end()) {
      same_size = it->second.x == size.x && it->second.y == size.y;
      it->second = size;
    } else {
      state.tiles[reinterpret_cast<uint64_t>(scene_targets)] = size;
    }
    if (state.tiles.size() > 65536u) {
      state.tiles.clear();
    }
  }
  const auto post_end = std::chrono::steady_clock::now();
  const double elapsed_ms =
      std::chrono::duration<double, std::milli>(pre_end - pre_start).count()
      + std::chrono::duration<double, std::milli>(post_end - post_start).count();
  const std::unique_lock lock(profiling::frame_stats.mutex);
  auto& values = profiling::frame_stats.values;
  if (created) {
    values.tile_buffers_created += 1u;
  }
  if (same_size) {
    values.tile_buffers_same_size += 1u;
  }
  values.unchanged_work_count_ms += elapsed_ms;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra unchanged_work: main module .text section is unavailable; Count Unchanged Work unavailable.");
      return;
    }
    const uint8_t* const update_transform =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_TRANSFORM_PATTERN);
    const uint8_t* const update_bone_data =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_BONE_DATA_PATTERN);
    const uint8_t* const update_dynamic_data =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_DYNAMIC_DATA_PATTERN);
    const uint8_t* const get_mesh_elements =
        pattern_scan::FindUniquePattern(text.begin, text.size, GET_MESH_ELEMENTS_PATTERN);
    const uint8_t* const create_tile_buffer =
        pattern_scan::FindUniquePattern(text.begin, text.size, CREATE_TILE_BUFFER_PATTERN);
    if (update_transform == nullptr || update_bone_data == nullptr || update_dynamic_data == nullptr
        || get_mesh_elements == nullptr || create_tile_buffer == nullptr) {
      renodx::utils::log::w(
          "fate-extra unchanged_work: one or more patterns were not found; Count Unchanged Work unavailable.");
      return;
    }
    state.update_transform = reinterpret_cast<UpdateTransform>(const_cast<uint8_t*>(update_transform));
    state.update_bone_data = reinterpret_cast<UpdateBoneData>(const_cast<uint8_t*>(update_bone_data));
    state.update_dynamic_data =
        reinterpret_cast<UpdateDynamicData>(const_cast<uint8_t*>(update_dynamic_data));
    state.get_mesh_elements = reinterpret_cast<GetMeshElements>(const_cast<uint8_t*>(get_mesh_elements));
    state.create_tile_buffer =
        reinterpret_cast<CreateTileBuffer>(const_cast<uint8_t*>(create_tile_buffer));
  }

  if (state.update_transform == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.update_transform, &HookUpdateTransform),
        renodx::utils::detour::Function(&state.update_bone_data, &HookUpdateBoneData),
        renodx::utils::detour::Function(&state.update_dynamic_data, &HookUpdateDynamicData),
        renodx::utils::detour::Function(&state.get_mesh_elements, &HookGetMeshElements),
        renodx::utils::detour::Function(&state.create_tile_buffer, &HookCreateTileBuffer),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.update_transform = nullptr;
    state.update_bone_data = nullptr;
    state.update_dynamic_data = nullptr;
    state.get_mesh_elements = nullptr;
    state.create_tile_buffer = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra unchanged_work: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.update_transform != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.update_transform, &HookUpdateTransform),
          renodx::utils::detour::Function(&state.update_bone_data, &HookUpdateBoneData),
          renodx::utils::detour::Function(&state.update_dynamic_data, &HookUpdateDynamicData),
          renodx::utils::detour::Function(&state.get_mesh_elements, &HookGetMeshElements),
          renodx::utils::detour::Function(&state.create_tile_buffer, &HookCreateTileBuffer),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra unchanged_work: hook removal failed: ", error.what());
    return;
  }
  state.device = nullptr;
  state.installed = false;
  const std::unique_lock lock(state.mutex);
  state.bones.clear();
  state.meshes.clear();
  state.tiles.clear();
  state.cleared = true;
}

}  // namespace fate_extra::unchanged_work

#endif
