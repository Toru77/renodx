#pragma once

#include <array>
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
#ifdef FATE_EXTRA_TRACY
#include <chrono>
#include <cmath>

#include "./profiling.hpp"
#endif

namespace fate_extra::object_updates {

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

#ifdef FATE_EXTRA_TRACY
struct BoundsAnchor {
  std::array<float, 3> origin = {};
  std::array<float, 3> extent = {};
  bool valid = false;
};

struct WobbleState {
  std::array<BoundsAnchor, 3> anchors = {};
};
#endif

struct State {
  std::mutex mutex;
  UpdateTransform update_transform = nullptr;
  const void* skeletal_transform_changed = nullptr;
  const void* refresh_cloth_transforms = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool cleared = true;
  std::unordered_map<uint64_t, ProxyState> objects;
#ifdef FATE_EXTRA_TRACY
  bool wobble_cleared = true;
  std::unordered_map<uint64_t, WobbleState> wobble;
#endif
};
inline State state;

inline constexpr uint32_t SETTLE_UPDATES = 4u;

#ifdef FATE_EXTRA_TRACY
inline constexpr std::array<float, 3> BOUNDS_MARGINS = {0.05f, 0.10f, 0.20f};
#endif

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

inline void __fastcall HookUpdateTransform(
    void* scene, const uint8_t* proxy, const uint8_t* world_bounds, const uint8_t* local_bounds,
    const uint8_t* local_to_world, const uint8_t* attachment_position, const void* previous_transform) {
#ifdef FATE_EXTRA_TRACY
  const bool measure = options::count_unchanged_work != 0.f;
  double part_a_ms = 0.0;
  double count_ms = 0.0;
  std::chrono::steady_clock::time_point block_start = {};
#endif
  const bool enabled = options::skip_unchanged_objects != 0.f;

  if (!enabled) {
#ifdef FATE_EXTRA_TRACY
    if (measure) {
      block_start = std::chrono::steady_clock::now();
    }
#endif
    {
      const std::unique_lock lock(state.mutex);
      if (!state.cleared) {
        state.objects.clear();
        state.cleared = true;
      }
    }
#ifdef FATE_EXTRA_TRACY
    if (measure) {
      part_a_ms += std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - block_start).count();
    }
#endif
  }
#ifdef FATE_EXTRA_TRACY
  if (!measure) {
    const std::unique_lock lock(state.mutex);
    if (!state.wobble_cleared) {
      state.wobble.clear();
      state.wobble_cleared = true;
    }
  }
  const bool active = enabled || measure;
#else
  const bool active = enabled;
#endif
  if (!active) {
    state.update_transform(
        scene, proxy, world_bounds, local_bounds, local_to_world, attachment_position, previous_transform);
    return;
  }

#ifdef FATE_EXTRA_TRACY
  if (measure) {
    block_start = std::chrono::steady_clock::now();
  }
#endif
  bool identical = false;
  bool same_place = false;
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
    same_place = local_to_world_equal && attachment_equal
                 && (!world_bounds_equal || !local_bounds_equal);
  }
#ifdef FATE_EXTRA_TRACY
  if (measure) {
    const double elapsed_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - block_start).count();
    if (enabled) {
      part_a_ms += elapsed_ms;
    } else {
      count_ms += elapsed_ms;
    }
  }
#endif

  bool notification_no_effect = false;
  const bool need_notification =
      identical
      && (
#ifdef FATE_EXTRA_TRACY
          measure ||
#endif
          (enabled && previous_unset));
  if (need_notification) {
#ifdef FATE_EXTRA_TRACY
    if (measure) {
      block_start = std::chrono::steady_clock::now();
    }
#endif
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
#ifdef FATE_EXTRA_TRACY
    if (measure) {
      const double elapsed_ms = std::chrono::duration<double, std::milli>(
          std::chrono::steady_clock::now() - block_start).count();
      if (enabled && previous_unset) {
        part_a_ms += elapsed_ms;
      } else {
        count_ms += elapsed_ms;
      }
    }
#endif
  }

  bool skip = false;
#ifdef FATE_EXTRA_TRACY
  if (measure) {
    block_start = std::chrono::steady_clock::now();
  }
#endif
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
#ifdef FATE_EXTRA_TRACY
  if (measure && enabled) {
    part_a_ms += std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - block_start).count();
  }
#endif

#ifdef FATE_EXTRA_TRACY
  std::array<bool, 3> bounds_inside = {};
  if (measure && proxy != nullptr && world_bounds != nullptr) {
    float bounds[7] = {};
    std::memcpy(bounds, world_bounds, sizeof(bounds));
    const auto take_anchor = [&](BoundsAnchor& anchor, std::size_t margin) {
      for (std::size_t axis = 0u; axis < 3u; ++axis) {
        anchor.origin[axis] = bounds[axis];
        anchor.extent[axis] = bounds[3u + axis] * (1.0f + BOUNDS_MARGINS[margin]);
      }
      anchor.valid = true;
    };
    block_start = std::chrono::steady_clock::now();
    {
      const std::unique_lock lock(state.mutex);
      state.wobble_cleared = false;
      auto& wobble = state.wobble[reinterpret_cast<uint64_t>(proxy)];
      if (!identical) {
        if (same_place) {
          for (std::size_t margin = 0u; margin < BOUNDS_MARGINS.size(); ++margin) {
            auto& anchor = wobble.anchors[margin];
            if (!anchor.valid) {
              take_anchor(anchor, margin);
              continue;
            }
            bool inside = true;
            for (std::size_t axis = 0u; axis < 3u; ++axis) {
              if (std::fabs(bounds[axis] - anchor.origin[axis]) + bounds[3u + axis] > anchor.extent[axis]
                  || bounds[3u + axis] < 0.5f * anchor.extent[axis]) {
                inside = false;
                break;
              }
            }
            if (inside) {
              bounds_inside[margin] = true;
            } else {
              take_anchor(anchor, margin);
            }
          }
        } else {
          for (std::size_t margin = 0u; margin < BOUNDS_MARGINS.size(); ++margin) {
            take_anchor(wobble.anchors[margin], margin);
          }
        }
      }
      if (state.wobble.size() > 65536u) {
        state.wobble.clear();
      }
    }
    count_ms += std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - block_start).count();
  }
#endif

  if (!skip) {
    state.update_transform(
        scene, proxy, world_bounds, local_bounds, local_to_world, attachment_position, previous_transform);
  }

#ifdef FATE_EXTRA_TRACY
  if (measure) {
    const std::unique_lock lock(profiling::frame_stats.mutex);
    auto& values = profiling::frame_stats.values;
    values.object_updates += 1u;
    if (identical) {
      values.object_updates_identical += 1u;
    }
    if (same_place) {
      values.object_updates_same_place += 1u;
    }
    if (skip) {
      values.object_updates_skipped += 1u;
    }
    if (identical && !notification_no_effect) {
      values.object_updates_identical_kept += 1u;
    }
    if (bounds_inside[0]) {
      values.bounds_inside_5 += 1u;
    }
    if (bounds_inside[1]) {
      values.bounds_inside_10 += 1u;
    }
    if (bounds_inside[2]) {
      values.bounds_inside_20 += 1u;
    }
    values.unchanged_work_count_ms += count_ms;
    values.object_update_hook_ms += part_a_ms;
  }
#endif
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
    if (update_transform == nullptr || skeletal_transform_changed == nullptr
        || refresh_cloth_transforms == nullptr) {
      renodx::utils::log::w(
          "fate-extra object_updates: one or more patterns were not found; Skip Unchanged Objects unavailable.");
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
#ifdef FATE_EXTRA_TRACY
    state.wobble.clear();
    state.wobble_cleared = true;
#endif
  }
}

}  // namespace fate_extra::object_updates
