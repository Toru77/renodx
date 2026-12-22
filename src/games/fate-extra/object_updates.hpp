#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::object_updates {

using namespace std::string_view_literals;

using UpdateTransform = void(__fastcall*)(
    void* scene, const uint8_t* proxy, const uint8_t* world_bounds, const uint8_t* local_bounds,
    const uint8_t* local_to_world, const uint8_t* attachment_position, const void* previous_transform);

struct ProxyState {
  const void* scene = nullptr;
  const void* scene_info = nullptr;
  uint32_t settled = 0u;
  uint64_t last_frame_index = 0u;
  bool has_last_frame = false;
};

struct State {
  std::mutex mutex;
  UpdateTransform update_transform = nullptr;
  const void* skeletal_transform_changed = nullptr;
  const void* refresh_cloth_transforms = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool cleared = true;
  std::unordered_map<uint64_t, ProxyState> objects;
};
inline State state;

inline constexpr uint32_t SETTLE_UPDATES = 4u;

inline constexpr std::array<int, 21> UPDATE_TRANSFORM_PATTERN = {
    0x48, 0x8B, 0xC4, 0x48, 0x89, 0x50, 0x10, 0x55, 0x41, 0x57, 0x48,
    0x8D, 0x68, 0xC8, 0x48, 0x81, 0xEC, 0x28, 0x01, 0x00, 0x00,
};

inline constexpr std::array<int, 27> SKELETAL_TRANSFORM_CHANGED_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF9, 0x48,
    0x8B, 0x89, 0x18, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x87, 0xC8, 0x01, 0x00, 0x00,
};

inline constexpr std::array<int, 18> REFRESH_CLOTH_TRANSFORMS_PATTERN = {
    0x4C, 0x8B, 0xDC, 0x45, 0x89, 0x43, 0x18, 0x41, 0x55,
    0x41, 0x56, 0x48, 0x81, 0xEC, 0xB8, 0x00, 0x00, 0x00,
};

inline constexpr std::array<int, 37> SET_TRANSFORM_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x0F,
    0x28, 0x02, 0x48, 0x8B, 0xF1, 0x48, 0x81, 0xC1, 0x90, 0x00, 0x00, 0x00, 0x49, 0x8B, 0xF9, 0x49,
    0x8B, 0xD8, 0x0F, 0x11, 0x01,
};

inline constexpr std::array<int, 33> MESH_OBJECT_RELEASE_PATTERN = {
    0x48, 0x8B, 0xC4, 0x53, 0x56, 0x41, 0x56, 0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00, 0x48, 0x89,
    0x68, 0xE0, 0x4C, 0x8B, 0xF1, 0x33, 0xED, 0x48, 0x89, 0x78, 0xD8, 0x39, 0xA9, 0x20, 0x01, 0x00,
    0x00,
};

inline constexpr std::array<int, 28> VELOCITY_FRAME_PATTERN = {
    0x48, 0x8B, 0x8B, 0x00, 0x28, 0x00, 0x00, 0x48, 0x89, 0x88, 0x90, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x83, 0x00, 0x28, 0x00, 0x00, 0x48, 0x89, 0x82, 0x98, 0x00, 0x00, 0x00,
};

inline constexpr std::array<pattern_scan::ByteCheck, 2> UPDATE_TRANSFORM_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x114u, .bytes = "\x80\x7A\x30\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x149u, .bytes = "\x48\x8B\x88\x20\x01\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 7> COMPARE_TRANSFORM_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x24u, .bytes = "\x41\x0F\x2E\x84\x03\x90\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x52u, .bytes = "\x0F\x2E\x81\xD0\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0xC4u, .bytes = "\x0F\x2E\x81\xE8\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0xD6u, .bytes = "\x0F\x2E\x81\xEC\x00\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x138u, .bytes = "\x0F\x2E\x81\x04\x01\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x14Au, .bytes = "\x0F\x2E\x81\x08\x01\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0x166u, .bytes = "\x0F\x2E\x81\x10\x01\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> SKELETAL_TRANSFORM_CHANGED_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x38u, .bytes = "\x48\x8B\x83\xB8\x00\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 4> REFRESH_CLOTH_TRANSFORMS_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x52u, .bytes = "\x4B\x8D\x2C\x80"sv},
    pattern_scan::ByteCheck{.offset = 0x56u, .bytes = "\x48\xC1\xE5\x06"sv},
    pattern_scan::ByteCheck{.offset = 0x5Au, .bytes = "\x48\x03\xA9\x18\x01\x00\x00"sv},
    pattern_scan::ByteCheck{.offset = 0xF0u, .bytes = "\x3B\xBD\x28\x01\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> SET_TRANSFORM_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0xE0u, .bytes = "\x48\xFF\xA0\xC0\x00\x00\x00"sv},
};

inline constexpr std::array<pattern_scan::ByteCheck, 1> MESH_OBJECT_RELEASE_CHECKS = {
    pattern_scan::ByteCheck{.offset = 0x131u, .bytes = "\x49\x81\xC4\x40\x01\x00\x00"sv},
};

inline void __fastcall HookUpdateTransform(
    void* scene, const uint8_t* proxy, const uint8_t* world_bounds, const uint8_t* local_bounds,
    const uint8_t* local_to_world, const uint8_t* attachment_position, const void* previous_transform) {
  const bool enabled = options::skip_unchanged_objects != 0.f;

  if (!enabled) {
    {
      const std::unique_lock lock(state.mutex);
      if (!state.cleared) {
        state.objects.clear();
        state.cleared = true;
      }
    }
    state.update_transform(
        scene, proxy, world_bounds, local_bounds, local_to_world, attachment_position, previous_transform);
    return;
  }

  bool identical = false;
  const bool previous_unset =
      previous_transform == nullptr
      || static_cast<const uint8_t*>(previous_transform)[0x30] == 0;
  if (proxy != nullptr && world_bounds != nullptr && local_bounds != nullptr
      && local_to_world != nullptr && attachment_position != nullptr) {
    const bool local_to_world_equal = std::memcmp(local_to_world, proxy + 0x90, 64u) == 0;
    const bool world_bounds_equal = std::memcmp(world_bounds, proxy + 0xD0, 28u) == 0;
    const bool local_bounds_equal = std::memcmp(local_bounds, proxy + 0xEC, 28u) == 0;
    const bool attachment_equal = std::memcmp(attachment_position, proxy + 0x108, 12u) == 0;
    identical = local_to_world_equal && world_bounds_equal && local_bounds_equal && attachment_equal;
  }

  bool notification_no_effect = false;
  const bool need_notification = identical && (enabled && previous_unset);
  if (need_notification) {
    const auto is_empty_function = [](const void* function) {
      if (function == nullptr) return false;
      const auto* const bytes = static_cast<const uint8_t*>(function);
      if (bytes[0] == 0xC3) return true;
      return bytes[0] == 0xC2 && bytes[1] == 0x00 && bytes[2] == 0x00;
    };
    void* vtable = nullptr;
    if (proxy != nullptr) {
      std::memcpy(&vtable, proxy, sizeof(vtable));
    }
    void* on_transform_changed = nullptr;
    if (vtable != nullptr) {
      std::memcpy(&on_transform_changed, static_cast<const uint8_t*>(vtable) + 0xC0,
                  sizeof(on_transform_changed));
    }
    if (on_transform_changed != nullptr) {
      if (is_empty_function(on_transform_changed)) {
        notification_no_effect = true;
      } else if (on_transform_changed == state.skeletal_transform_changed) {
        void* mesh_object = nullptr;
        std::memcpy(&mesh_object, proxy + 0x1C8, sizeof(mesh_object));
        void* mesh_vtable = nullptr;
        if (mesh_object != nullptr) {
          std::memcpy(&mesh_vtable, mesh_object, sizeof(mesh_vtable));
        }
        void* mesh_transform = nullptr;
        if (mesh_vtable != nullptr) {
          std::memcpy(&mesh_transform, static_cast<const uint8_t*>(mesh_vtable) + 0xB8,
                      sizeof(mesh_transform));
        }
        if (mesh_transform != nullptr) {
          if (is_empty_function(mesh_transform)) {
            notification_no_effect = true;
          } else if (mesh_transform == state.refresh_cloth_transforms) {
            const uint8_t* lod_array = nullptr;
            int32_t lod_count = 0;
            std::memcpy(&lod_array, static_cast<const uint8_t*>(mesh_object) + 0x118,
                        sizeof(lod_array));
            std::memcpy(&lod_count, static_cast<const uint8_t*>(mesh_object) + 0x120,
                        sizeof(lod_count));
            if (lod_array != nullptr && lod_count >= 1 && lod_count <= 8) {
              notification_no_effect = true;
              for (int32_t i = 0; i < lod_count; ++i) {
                int32_t cloth_vertex_factories = 0;
                std::memcpy(&cloth_vertex_factories,
                            lod_array + static_cast<std::size_t>(i) * 0x140u + 0x128,
                            sizeof(cloth_vertex_factories));
                if (cloth_vertex_factories != 0) {
                  notification_no_effect = false;
                  break;
                }
              }
            }
          }
        }
      }
    }
  }

  bool skip = false;
  if (enabled) {
    if (scene != nullptr && proxy != nullptr) {
      uint64_t frame_index = 0u;
      std::memcpy(&frame_index, static_cast<const uint8_t*>(scene) + 0x2800, sizeof(frame_index));
      const void* scene_info = nullptr;
      std::memcpy(&scene_info, proxy + 0x120, sizeof(scene_info));
      const std::unique_lock lock(state.mutex);
      auto& entry = state.objects[reinterpret_cast<uint64_t>(proxy)];
      if (entry.scene != scene || entry.scene_info != scene_info) {
        entry.scene = scene;
        entry.scene_info = scene_info;
        entry.settled = 0u;
        entry.last_frame_index = 0u;
        entry.has_last_frame = false;
      }
      if (previous_unset && identical && notification_no_effect
          && entry.settled >= SETTLE_UPDATES) {
        skip = true;
      }
      if (!skip) {
        if (previous_unset && identical) {
          if (!entry.has_last_frame || entry.last_frame_index != frame_index) {
            ++entry.settled;
            entry.last_frame_index = frame_index;
            entry.has_last_frame = true;
          }
        } else {
          entry.settled = 0u;
          entry.has_last_frame = false;
        }
        state.cleared = false;
        if (state.objects.size() > 65536u) {
          state.objects.clear();
        }
      }
    }
  }

  if (!skip) {
    state.update_transform(
        scene, proxy, world_bounds, local_bounds, local_to_world, attachment_position, previous_transform);
  }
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
          "fate-extra object_updates: main module .text section is unavailable; Skip Unchanged Objects unavailable.");
      return;
    }
    const uint8_t* const update_transform =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_TRANSFORM_PATTERN);
    const uint8_t* const skeletal_transform_changed =
        pattern_scan::FindUniquePattern(text.begin, text.size, SKELETAL_TRANSFORM_CHANGED_PATTERN);
    const uint8_t* const refresh_cloth_transforms =
        pattern_scan::FindUniquePattern(text.begin, text.size, REFRESH_CLOTH_TRANSFORMS_PATTERN);
    const uint8_t* const set_transform =
        pattern_scan::FindUniquePattern(text.begin, text.size, SET_TRANSFORM_PATTERN);
    const uint8_t* const mesh_object_release =
        pattern_scan::FindUniquePattern(text.begin, text.size, MESH_OBJECT_RELEASE_PATTERN);
    const uint8_t* const velocity_frame =
        pattern_scan::FindUniquePattern(text.begin, text.size, VELOCITY_FRAME_PATTERN);
    if (update_transform == nullptr || skeletal_transform_changed == nullptr
        || refresh_cloth_transforms == nullptr || set_transform == nullptr
        || mesh_object_release == nullptr || velocity_frame == nullptr) {
      renodx::utils::log::w(
          "fate-extra object_updates: one or more patterns were not found; Skip Unchanged Objects unavailable.");
      return;
    }
    const uint8_t* const compare_transform =
        pattern_scan::ResolveCall(text, update_transform + 0x63);
    if (!pattern_scan::MatchesAll(text, update_transform, UPDATE_TRANSFORM_CHECKS)
        || !pattern_scan::MatchesAll(text, compare_transform, COMPARE_TRANSFORM_CHECKS)
        || !pattern_scan::MatchesAll(text, skeletal_transform_changed,
                                     SKELETAL_TRANSFORM_CHANGED_CHECKS)
        || !pattern_scan::MatchesAll(text, refresh_cloth_transforms,
                                     REFRESH_CLOTH_TRANSFORMS_CHECKS)
        || !pattern_scan::MatchesAll(text, set_transform, SET_TRANSFORM_CHECKS)
        || !pattern_scan::MatchesAll(text, mesh_object_release, MESH_OBJECT_RELEASE_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra object_updates: checks do not match; Skip Unchanged Objects unavailable.");
      return;
    }
    state.update_transform = reinterpret_cast<UpdateTransform>(const_cast<uint8_t*>(update_transform));
    state.skeletal_transform_changed = skeletal_transform_changed;
    state.refresh_cloth_transforms = refresh_cloth_transforms;
  }

  if (state.update_transform == nullptr) return;
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.update_transform, &HookUpdateTransform),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.update_transform = nullptr;
    state.skeletal_transform_changed = nullptr;
    state.refresh_cloth_transforms = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra object_updates: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.update_transform != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.update_transform, &HookUpdateTransform),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra object_updates: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.device = nullptr;
  state.installed = false;
  {
    const std::unique_lock lock(state.mutex);
    state.objects.clear();
    state.cleared = true;
  }
}

}  // namespace fate_extra::object_updates
