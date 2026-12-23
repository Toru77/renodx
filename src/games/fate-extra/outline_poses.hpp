#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <string_view>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./material_copies.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"
#include "./view_distance.hpp"

namespace fate_extra::outline_poses {

using namespace std::string_view_literals;

using RefreshPosesFn = void(__fastcall*)(
    uint8_t* character, float delta, bool flag, const float* viewpoint, const void* context);
using GetMeshComponentFn = uint8_t*(__fastcall*)(uint8_t* character);
using SkinnedMeshClassFn = uint8_t*(__fastcall*)();
using SetKeepPoseFn = void(__fastcall*)(uint8_t* mesh, bool keep_pose);

inline constexpr std::size_t GET_MESH_COMPONENT_CALL_OFFSET = 0x7Fu;
inline constexpr std::size_t SKINNED_MESH_CLASS_CALL_OFFSET = 0xDEu;
inline constexpr std::size_t SET_KEEP_POSE_FALSE_CALL_OFFSET = 0x10Eu;
inline constexpr std::size_t SET_KEEP_POSE_TRUE_CALL_OFFSET = 0x1B0u;

inline constexpr std::size_t CHARACTER_HIDDEN_FLAGS_OFFSET = 0x58u;
inline constexpr uint8_t CHARACTER_HIDDEN_BIT = 0x20u;
inline constexpr std::size_t CHARACTER_NEEDS_FRESH_POSE_OFFSET = 0x514u;
inline constexpr std::size_t COMPONENT_MESHES_OFFSET = 0xB8u;
inline constexpr std::size_t COMPONENT_MESH_COUNT_OFFSET = 0xC0u;
inline constexpr std::size_t MESH_CLASS_OFFSET = 0x10u;
inline constexpr std::size_t MESH_VTABLE_OFFSET = 0u;
inline constexpr std::size_t MESH_VISIBLE_SLOT_OFFSET = 0x478u;
inline constexpr std::size_t MESH_NEEDS_KEEP_POSE_OFFSET = 0x6D4u;
inline constexpr std::size_t MESH_DRAWN_FLAGS_OFFSET = 0x741u;
inline constexpr uint8_t MESH_RECENTLY_DRAWN_BIT = 0x08u;
inline constexpr std::size_t MESH_VISIBILITY_FLAGS_OFFSET = 0x14Du;
inline constexpr uint8_t MESH_HIDDEN_IN_GAME_BIT = 0x04u;
inline constexpr std::size_t MESH_LOCATION_OFFSET = 0x100u;
inline constexpr std::size_t MESH_DRAW_DISTANCE_OFFSET = 0x2B4u;
inline constexpr std::size_t CLASS_TABLE_OFFSET = 0x30u;
inline constexpr std::size_t CLASS_DEPTH_OFFSET = 0x38u;
inline constexpr float KEEP_POSE_MARGIN_UNITS = 100.f;

inline constexpr std::array<int, 36> REFRESH_POSES_PATTERN = {
    0x40, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x78, 0xF6, 0x41, 0x58, 0x20,
    0x4D, 0x8B, 0xF9, 0x48, 0x8B, 0xF1, 0x0F, 0x85, -1, -1, -1, -1,
    0x48, 0x8B, 0x81, 0x30, 0x01, 0x00, 0x00, 0x4C, 0x89, 0x74, 0x24, 0x70,
};

inline constexpr std::array<pattern_scan::ByteCheck, 15> REFRESH_POSES_CHECKS = {{
    {.offset = 0x08u, .bytes = "\xF6\x41\x58\x20"sv},
    {.offset = 0x84u, .bytes = "\x48\x85\xC0"sv},
    {.offset = 0x9Du, .bytes = "\x48\x8B\xB8\xB8\x00\x00\x00\x48\x63\x80\xC0\x00\x00\x00"sv},
    {.offset = 0xD2u, .bytes = "\x48\x8B\x1F\x48\x85\xDB"sv},
    {.offset = 0xE3u, .bytes = "\x48\x8B\x53\x10\x4C\x8D\x40\x30\x48\x63\x40\x38\x3B\x42\x38"sv},
    {.offset = 0xF8u, .bytes = "\x48\x8B\xC8\x48\x8B\x42\x30\x4C\x39\x04\xC8"sv},
    {.offset = 0x109u, .bytes = "\x33\xD2\x48\x8B\xCB"sv},
    {.offset = 0x113u, .bytes = "\x80\xBB\xD4\x06\x00\x00\x00"sv},
    {.offset = 0x120u, .bytes = "\xF6\x83\x41\x07\x00\x00\x08"sv},
    {.offset = 0x12Du, .bytes = "\x48\x8B\x03\x48\x8B\xCB\xFF\x90\x78\x04\x00\x00\x84\xC0"sv},
    {.offset = 0x13Du, .bytes = "\xF6\x83\x4D\x01\x00\x00\x04"sv},
    {.offset = 0x146u, .bytes = "\xF2\x0F\x10\x83\x00\x01\x00\x00\x8B\x83\x08\x01\x00\x00"sv},
    {.offset = 0x157u, .bytes = "\xF3\x0F\x10\x8B\xB4\x02\x00\x00"sv},
    {.offset = 0x1A2u, .bytes = "\x80\xBE\x14\x05\x00\x00\x00"sv},
    {.offset = 0x1ABu, .bytes = "\xB2\x01\x48\x8B\xCB"sv},
}};

struct State {
  reshade::api::device* device = nullptr;
  RefreshPosesFn refresh_poses = nullptr;
  GetMeshComponentFn get_mesh_component = nullptr;
  SkinnedMeshClassFn skinned_mesh_class = nullptr;
  SetKeepPoseFn set_keep_pose = nullptr;
  bool installed = false;
};
inline State state;

inline void __fastcall HookRefreshPoses(
    uint8_t* character, float delta, bool flag, const float* viewpoint, const void* context) {
  state.refresh_poses(character, delta, flag, viewpoint, context);
  if (!view_distance::state.installed) return;
  const int option = std::clamp(
      static_cast<int>(options::view_distance), 0, static_cast<int>(options::ViewDistance::X3));
  if (option == static_cast<int>(options::ViewDistance::GAME)) return;
  if (character == nullptr || viewpoint == nullptr) return;
  if ((material_copies::ReadAt<uint8_t>(character, CHARACTER_HIDDEN_FLAGS_OFFSET)
       & CHARACTER_HIDDEN_BIT) != 0u) {
    return;
  }
  if (material_copies::ReadAt<uint8_t>(character, CHARACTER_NEEDS_FRESH_POSE_OFFSET) == 0u) return;
  if (view_distance::state.variable.count == 0u
      || view_distance::state.variable.values[0].address == nullptr) {
    return;
  }
  const float scale = std::bit_cast<float>(
      std::atomic_ref<uint32_t>(*view_distance::state.variable.values[0].address)
          .load(std::memory_order_relaxed));
  if (!std::isfinite(scale) || scale <= 0.f) return;
  uint8_t* const component = state.get_mesh_component(character);
  if (component == nullptr) return;
  uint8_t* const meshes = material_copies::ReadAt<uint8_t*>(component, COMPONENT_MESHES_OFFSET);
  const int32_t mesh_count =
      material_copies::ReadAt<int32_t>(component, COMPONENT_MESH_COUNT_OFFSET);
  if (meshes == nullptr || mesh_count <= 0) return;
  for (int32_t mesh_index = 0; mesh_index < mesh_count; ++mesh_index) {
    uint8_t* const mesh = material_copies::ReadAt<uint8_t*>(
        meshes, static_cast<std::size_t>(mesh_index) * sizeof(void*));
    if (mesh == nullptr) continue;
    uint8_t* const skinned_class = state.skinned_mesh_class();
    if (skinned_class == nullptr) continue;
    uint8_t* const mesh_class = material_copies::ReadAt<uint8_t*>(mesh, MESH_CLASS_OFFSET);
    if (mesh_class == nullptr) continue;
    const int32_t depth = material_copies::ReadAt<int32_t>(skinned_class, CLASS_DEPTH_OFFSET);
    if (depth < 0 || depth > material_copies::ReadAt<int32_t>(mesh_class, CLASS_DEPTH_OFFSET)) {
      continue;
    }
    uint8_t* const class_table =
        material_copies::ReadAt<uint8_t*>(mesh_class, CLASS_TABLE_OFFSET);
    if (class_table == nullptr) continue;
    if (material_copies::ReadAt<uint8_t*>(
            class_table, static_cast<std::size_t>(depth) * sizeof(void*))
        != skinned_class + CLASS_TABLE_OFFSET) {
      continue;
    }
    if (material_copies::ReadAt<uint8_t>(mesh, MESH_NEEDS_KEEP_POSE_OFFSET) == 0u) continue;
    if ((material_copies::ReadAt<uint8_t>(mesh, MESH_DRAWN_FLAGS_OFFSET)
         & MESH_RECENTLY_DRAWN_BIT) != 0u) {
      continue;
    }
    const void* const vtable = material_copies::ReadAt<const void*>(mesh, MESH_VTABLE_OFFSET);
    if (vtable == nullptr) continue;
    const void* const is_visible_address =
        material_copies::ReadAt<const void*>(vtable, MESH_VISIBLE_SLOT_OFFSET);
    if (is_visible_address == nullptr) continue;
    const auto is_visible = reinterpret_cast<bool(__fastcall*)(uint8_t*)>(
        const_cast<void*>(is_visible_address));
    if (!is_visible(mesh)) continue;
    if ((material_copies::ReadAt<uint8_t>(mesh, MESH_VISIBILITY_FLAGS_OFFSET)
         & MESH_HIDDEN_IN_GAME_BIT) != 0u) {
      continue;
    }
    const float stored_limit =
        material_copies::ReadAt<float>(mesh, MESH_DRAW_DISTANCE_OFFSET);
    if (!std::isfinite(stored_limit) || stored_limit <= 0.f) continue;
    const float limit = stored_limit * scale + KEEP_POSE_MARGIN_UNITS;
    const float dx =
        material_copies::ReadAt<float>(mesh, MESH_LOCATION_OFFSET) - viewpoint[0];
    const float dy =
        material_copies::ReadAt<float>(mesh, MESH_LOCATION_OFFSET + sizeof(float)) - viewpoint[1];
    const float dz = material_copies::ReadAt<float>(
                         mesh, MESH_LOCATION_OFFSET + 2u * sizeof(float))
                     - viewpoint[2];
    if (dx * dx + dy * dy + dz * dz > limit * limit) continue;
    state.set_keep_pose(mesh, true);
  }
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto warn = [](const char* reason) {
      renodx::utils::log::w(
          "fate-extra outline_poses: ", reason,
          "; outlines can appear in an old pose with View Distance x2 or x3.");
    };
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      warn("main module .text section is unavailable");
      return;
    }
    const uint8_t* const refresh_poses =
        pattern_scan::FindUniquePattern(text.begin, text.size, REFRESH_POSES_PATTERN);
    if (refresh_poses == nullptr) {
      warn("pattern was not found");
      return;
    }
    const uint8_t* const get_mesh_component =
        pattern_scan::ResolveCall(text, refresh_poses + GET_MESH_COMPONENT_CALL_OFFSET);
    const uint8_t* const skinned_mesh_class =
        pattern_scan::ResolveCall(text, refresh_poses + SKINNED_MESH_CLASS_CALL_OFFSET);
    const uint8_t* const set_keep_pose_false =
        pattern_scan::ResolveCall(text, refresh_poses + SET_KEEP_POSE_FALSE_CALL_OFFSET);
    const uint8_t* const set_keep_pose_true =
        pattern_scan::ResolveCall(text, refresh_poses + SET_KEEP_POSE_TRUE_CALL_OFFSET);
    if (get_mesh_component == nullptr || skinned_mesh_class == nullptr
        || set_keep_pose_false == nullptr || set_keep_pose_true == nullptr
        || set_keep_pose_false != set_keep_pose_true) {
      warn("calls do not match");
      return;
    }
    if (!pattern_scan::MatchesAll(text, refresh_poses, REFRESH_POSES_CHECKS)) {
      warn("fields do not match");
      return;
    }
    state.get_mesh_component =
        reinterpret_cast<GetMeshComponentFn>(const_cast<uint8_t*>(get_mesh_component));
    state.skinned_mesh_class =
        reinterpret_cast<SkinnedMeshClassFn>(const_cast<uint8_t*>(skinned_mesh_class));
    state.set_keep_pose =
        reinterpret_cast<SetKeepPoseFn>(const_cast<uint8_t*>(set_keep_pose_true));
    state.refresh_poses =
        reinterpret_cast<RefreshPosesFn>(const_cast<uint8_t*>(refresh_poses));
  }

  if (state.refresh_poses == nullptr || state.get_mesh_component == nullptr
      || state.skinned_mesh_class == nullptr || state.set_keep_pose == nullptr) {
    return;
  }
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.refresh_poses, &HookRefreshPoses),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.refresh_poses = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra outline_poses: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.refresh_poses != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.refresh_poses, &HookRefreshPoses),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra outline_poses: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the resolved functions for the next device.
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::outline_poses
