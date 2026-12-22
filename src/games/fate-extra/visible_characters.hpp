#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <numbers>
#include <string_view>
#include <vector>
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#endif

#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./options.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::visible_characters {

using namespace std::string_view_literals;

using CameraManagerFn = uint8_t*(__fastcall*)(uint8_t* component, int32_t index);
using ViewTargetActorFn = uint8_t*(__fastcall*)(uint8_t* manager);
using PassFn = void(__fastcall*)(uint8_t* component);
using FullUpdateFn = void(__fastcall*)(uint8_t* toon, float delta);

inline constexpr std::size_t MAX_PENDING = 256u;

struct Pending {
  uint8_t* component = nullptr;
  int32_t index = 0;
  int32_t serial = 0;
  float angle = 0.f;
#ifdef FATE_EXTRA_TRACY
  float cut_time = 0.f;
#endif
};

struct State {
  CameraManagerFn camera_manager = nullptr;
  ViewTargetActorFn view_target_actor = nullptr;
  PassFn pass = nullptr;
  FullUpdateFn full_update = nullptr;
  uint8_t* camera_actor_class = nullptr;
  uint8_t* cine_camera_component_class = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool in_pass = false;
  bool view_valid = false;
  float view_position[3] = {};
  float view_forward[3] = {};
  float view_half_angle = 0.f;
  std::vector<Pending> pending;
#ifdef FATE_EXTRA_TRACY
  uint64_t tick_index = 0u;
  uint64_t normal_tick = 0u;
  std::array<uint8_t*, 256> normal_updates = {};
  std::size_t normal_count = 0u;
  uint64_t drawn_early = 0u;
  int pass_at_once = 0;
  int pass_delayed = 0;
  int pass_drawn = 0;
  int pass_twice = 0;
  float view_cut_time = 0.f;
#endif
};
inline State state;

struct PassGuard {
  bool* flag = nullptr;
  explicit PassGuard(bool* value) : flag(value) { *flag = true; }
  ~PassGuard() { *flag = false; }
};

inline constexpr std::array<int, 24> CUTSCENE_TICK_PATTERN = {
    0x40, 0x57, 0x48, 0x83, 0xEC, 0x70, 0x48, 0x8B, 0xF9, 0xE8, -1, -1, -1, -1,
    0x48, 0x83, 0xBF, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x75, 0x11,
};

inline constexpr std::array<int, 22> PASS_PATTERN = {
    0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24,
    0x60, 0xFF, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xA0, 0x01, 0x00, 0x00,
};

inline constexpr std::array<int, 26> FULL_UPDATE_PATTERN = {
    0x40, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0x48, 0x83, 0xB9, 0x30,
    0x01, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF9, 0x0F, 0x84, -1, -1, -1, -1,
};

inline constexpr std::array<int, 32> CINE_CAMERA_VIEW_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x0F, 0x29, 0x74, 0x24, 0x20, 0x49,
    0x8B, 0xD8, 0x0F, 0x28, 0xF1, 0x48, 0x8B, 0xF9, 0xE8, -1, -1, -1, -1, 0x4C, 0x8B, 0xC3,
};

inline constexpr std::array<int, 32> CINE_CAMERA_TICK_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x48, 0x8B, 0xEC, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,
    0x0F, 0x29, 0x74, 0x24, 0x70, 0x48, 0x8B, 0xD9, 0x0F, 0x28, 0xF1, 0xE8, -1, -1, -1, -1,
};

inline constexpr std::array<int, 40> TOON_TICK_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x0F, 0x29, 0x74, 0x24, 0x20, 0x48, 0x8B, 0xD9, 0x0F, 0x28,
    0xF1, 0xE8, -1, -1, -1, -1, 0x84, 0xC0, 0x74, 0x08, 0x48, 0x8B, 0xCB, 0xE8, -1, -1, -1, -1, 0x8B,
    0x83, 0x5C, 0x06, 0x00, 0x00,
};

inline constexpr std::array<int, 28> UPDATE_BOUNDS_PATTERN = {
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0xF6, 0x81, 0x4D, 0x01, 0x00, 0x00, 0x10, 0x48, 0x8B, 0xD9,
    0x74, 0x3C, 0x48, 0x8B, 0x81, 0xC0, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0,
};

// UObject::Rename: class and class base list fields.
inline constexpr std::array<pattern_scan::ByteCheck, 4> RENAME_CHECKS = {{
    {.offset = 0x38u, .bytes = "\x48\x8B\x41\x10"sv},
    {.offset = 0x47u, .bytes = "\x49\x8D\x50\x30"sv},
    {.offset = 0x4Fu, .bytes = "\x3B\x48\x38"sv},
    {.offset = 0x54u, .bytes = "\x48\x8B\x40\x30"sv},
}};

// APlayerCameraManager next view target.
inline constexpr std::array<pattern_scan::ByteCheck, 1> VIEW_TARGET_CHECKS = {{
    {.offset = 0xAu, .bytes = "\x48\x83\xB9\xE0\x16\x00\x00\x00"sv},
}};

// ACineCameraActor: camera component, root component and world position.
inline constexpr std::array<pattern_scan::ByteCheck, 3> CINE_CAMERA_TICK_CHECKS = {{
    {.offset = 0x20u, .bytes = "\x48\x83\xBB\x28\x02\x00\x00\x00"sv},
    {.offset = 0x4Fu, .bytes = "\x48\x8B\x83\x30\x01\x00\x00"sv},
    {.offset = 0x5Bu, .bytes = "\x0F\x10\x88\xD0\x01\x00\x00"sv},
}};

// UCameraComponent view: world rotation, camera position and field of view.
inline constexpr std::array<pattern_scan::ByteCheck, 3> CAMERA_VIEW_CHECKS = {{
    {.offset = 0x7B0u, .bytes = "\x0F\x10\x8B\xC0\x01\x00\x00"sv},
    {.offset = 0xE05u, .bytes = "\x0F\x10\x8B\xD0\x01\x00\x00"sv},
    {.offset = 0xEF2u, .bytes = "\xF3\x0F\x10\x83\x50\x02\x00\x00"sv},
}};

// UCineCameraComponent view: focal length and sensor width.
inline constexpr std::array<pattern_scan::ByteCheck, 2> CINE_CAMERA_VIEW_CHECKS = {{
    {.offset = 0xB4u, .bytes = "\xF3\x0F\x10\x8B\x78\x09\x00\x00"sv},
    {.offset = 0xE5u, .bytes = "\xF3\x0F\x59\x83\xFC\x08\x00\x00"sv},
}};

// UHXToonMaterialParameter tick: mesh list, always update and owner.
inline constexpr std::array<pattern_scan::ByteCheck, 3> TOON_TICK_CHECKS = {{
    {.offset = 0x55u, .bytes = "\x48\x8D\x93\xB8\x00\x00\x00"sv},
    {.offset = 0xC4u, .bytes = "\x80\xBB\xC0\x01\x00\x00\x00"sv},
    {.offset = 0xD5u, .bytes = "\x48\x8B\x8B\xA0\x00\x00\x00"sv},
}};

// Mesh list count.
inline constexpr std::array<pattern_scan::ByteCheck, 1> MESH_FILL_CHECKS = {{
    {.offset = 0x19u, .bytes = "\x44\x89\x6A\x08"sv},
}};

// UActorComponent world.
inline constexpr std::array<pattern_scan::ByteCheck, 1> FULL_UPDATE_CHECKS = {{
    {.offset = 0x6Bu, .bytes = "\x48\x8B\x87\xA8\x00\x00\x00"sv},
}};

// USceneComponent bounds.
inline constexpr std::array<pattern_scan::ByteCheck, 3> UPDATE_BOUNDS_CHECKS = {{
    {.offset = 0x66u, .bytes = "\x0F\x11\x83\x00\x01\x00\x00"sv},
    {.offset = 0x72u, .bytes = "\xF2\x0F\x11\x8B\x10\x01\x00\x00"sv},
    {.offset = 0x7Du, .bytes = "\x89\x83\x18\x01\x00\x00"sv},
}};

inline bool AllFinite(const float* values, std::size_t count) {
  for (std::size_t i = 0u; i < count; ++i) {
    if (!std::isfinite(values[i])) return false;
  }
  return true;
}

inline bool IsA(const uint8_t* object, const uint8_t* class_object) {
  if (object == nullptr || class_object == nullptr) return false;
  const uint8_t* object_class = nullptr;
  std::memcpy(&object_class, object + 0x10, sizeof(object_class));
  if (object_class == nullptr) return false;
  int32_t class_depth = 0;
  int32_t object_depth = 0;
  std::memcpy(&class_depth, class_object + 0x38, sizeof(class_depth));
  std::memcpy(&object_depth, object_class + 0x38, sizeof(object_depth));
  if (class_depth < 0 || class_depth > object_depth) return false;
  const uint8_t* const* object_array = nullptr;
  std::memcpy(&object_array, object_class + 0x30, sizeof(object_array));
  if (object_array == nullptr) return false;
  const uint8_t* entry = nullptr;
  std::memcpy(&entry, object_array + class_depth, sizeof(entry));
  return entry == class_object + 0x30;
}

inline void RemovePending(uint8_t* component) {
  bool found = false;
  for (std::size_t i = 0u; i < state.pending.size(); ++i) {
    if (state.pending[i].component != component) continue;
    found = true;
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      const Pending& entry = state.pending[i];
      bool drawn = false;
      uint8_t* meshes = nullptr;
      int32_t mesh_count = 0;
      if (entry.component != nullptr) {
        std::memcpy(&meshes, entry.component + 0xB8, sizeof(meshes));
        std::memcpy(&mesh_count, entry.component + 0xC0, sizeof(mesh_count));
      }
      if (meshes != nullptr && mesh_count > 0 && mesh_count <= 64 && std::isfinite(entry.cut_time)) {
        for (int32_t m = 0; m < mesh_count; ++m) {
          uint8_t* mesh = nullptr;
          std::memcpy(&mesh, meshes + static_cast<std::size_t>(m) * sizeof(mesh), sizeof(mesh));
          if (mesh == nullptr) continue;
          float last_drawn = 0.f;
          std::memcpy(&last_drawn, mesh + 0x338, sizeof(last_drawn));
          if (std::isfinite(last_drawn) && last_drawn >= entry.cut_time) {
            drawn = true;
            break;
          }
        }
      }
      if (drawn) ++state.drawn_early;
      TracyPlot("Delayed characters drawn early", static_cast<int64_t>(state.drawn_early));
    }
#endif
    state.pending.erase(state.pending.begin() + static_cast<std::ptrdiff_t>(i));
    break;
  }
#ifdef FATE_EXTRA_TRACY
  if (found && TracyIsConnected) {
    TracyPlot("Characters waiting for update", static_cast<int64_t>(state.pending.size()));
  }
#else
  (void)found;
#endif
}

inline void __fastcall HookPass(uint8_t* component) {
  if (!game_objects::IsGameThread() || options::update_visible_characters_first == 0.f) {
    state.pass(component);
    return;
  }
#ifdef FATE_EXTRA_TRACY
  ZoneScopedN("Update characters at cut");
  const char* view_reason = "ok";
#endif
  state.view_valid = false;
  if (state.camera_actor_class == nullptr) {
    state.camera_actor_class = static_cast<uint8_t*>(game_objects::Find(L"/Script/Engine.CameraActor"));
  }
  if (state.cine_camera_component_class == nullptr) {
    state.cine_camera_component_class =
        static_cast<uint8_t*>(game_objects::Find(L"/Script/CinematicCamera.CineCameraComponent"));
  }
  uint8_t* const manager = state.camera_manager != nullptr ? state.camera_manager(component, 0) : nullptr;
  if (state.camera_actor_class == nullptr) {
#ifdef FATE_EXTRA_TRACY
    view_reason = "no camera class";
#endif
  } else if (state.cine_camera_component_class == nullptr) {
#ifdef FATE_EXTRA_TRACY
    view_reason = "no cine class";
#endif
  } else if (manager == nullptr) {
#ifdef FATE_EXTRA_TRACY
    view_reason = "no manager";
#endif
  } else {
    uint8_t* pending_view_target = nullptr;
    std::memcpy(&pending_view_target, manager + 0x16E0, sizeof(pending_view_target));
    if (pending_view_target != nullptr) {
#ifdef FATE_EXTRA_TRACY
      view_reason = "blend";
#endif
    } else {
      uint8_t* const actor = state.view_target_actor != nullptr ? state.view_target_actor(manager) : nullptr;
      if (actor == nullptr) {
#ifdef FATE_EXTRA_TRACY
        view_reason = "no actor";
#endif
      } else if (!IsA(actor, state.camera_actor_class)) {
#ifdef FATE_EXTRA_TRACY
        view_reason = "not camera";
#endif
      } else {
        uint8_t* camera = nullptr;
        std::memcpy(&camera, actor + 0x228, sizeof(camera));
        if (camera == nullptr) {
#ifdef FATE_EXTRA_TRACY
          view_reason = "no component";
#endif
        } else {
          float position[3] = {};
          float rotation[4] = {};
          float field_of_view = 0.f;
          std::memcpy(position, camera + 0x1D0, sizeof(position));
          std::memcpy(rotation, camera + 0x1C0, sizeof(rotation));
          std::memcpy(&field_of_view, camera + 0x250, sizeof(field_of_view));
          const float rotation_length = std::sqrt(
              rotation[0] * rotation[0] + rotation[1] * rotation[1] + rotation[2] * rotation[2]
              + rotation[3] * rotation[3]);
          bool valid = AllFinite(position, 3u) && AllFinite(rotation, 4u)
                       && std::isfinite(rotation_length) && rotation_length > 0.f
                       && std::isfinite(field_of_view);
          float forward[3] = {};
          if (valid) {
            const float x = rotation[0] / rotation_length;
            const float y = rotation[1] / rotation_length;
            const float z = rotation[2] / rotation_length;
            const float w = rotation[3] / rotation_length;
            forward[0] = 1.f - 2.f * (y * y + z * z);
            forward[1] = 2.f * (x * y + w * z);
            forward[2] = 2.f * (x * z - w * y);
            valid = AllFinite(forward, 3u);
          }
          if (valid && IsA(camera, state.cine_camera_component_class)) {
            float sensor_width = 0.f;
            float focal_length = 0.f;
            std::memcpy(&sensor_width, camera + 0x8FC, sizeof(sensor_width));
            std::memcpy(&focal_length, camera + 0x978, sizeof(focal_length));
            if (!std::isfinite(sensor_width) || !std::isfinite(focal_length)
                || sensor_width <= 0.f || focal_length <= 0.f) {
              valid = false;
            } else {
              const float cine_fov = 2.f * std::atan(sensor_width / (2.f * focal_length))
                                     * (180.f / std::numbers::pi_v<float>);
              if (!std::isfinite(cine_fov)) {
                valid = false;
              } else if (cine_fov > field_of_view) {
                field_of_view = cine_fov;
              }
            }
          }
          if (!valid || !(field_of_view >= 1.f && field_of_view <= 170.f)) {
#ifdef FATE_EXTRA_TRACY
            view_reason = "bad values";
#endif
          } else {
            const float half_angle = std::atan(
                                         std::tan(field_of_view * 0.5f * std::numbers::pi_v<float> / 180.f)
                                         * std::sqrt(2.f))
                                     + 10.f * std::numbers::pi_v<float> / 180.f;
            if (!std::isfinite(half_angle)) {
#ifdef FATE_EXTRA_TRACY
              view_reason = "bad values";
#endif
            } else {
              state.view_valid = true;
              std::memcpy(state.view_position, position, sizeof(position));
              std::memcpy(state.view_forward, forward, sizeof(forward));
              state.view_half_angle = half_angle;
#ifdef FATE_EXTRA_TRACY
              if (TracyIsConnected) {
                float cut_time = std::numeric_limits<float>::quiet_NaN();
                uint8_t* world = nullptr;
                if (component != nullptr) {
                  std::memcpy(&world, component + 0xA8, sizeof(world));
                }
                if (world != nullptr) {
                  std::memcpy(&cut_time, world + 0x5A0, sizeof(cut_time));
                }
                state.view_cut_time = std::isfinite(cut_time)
                                          ? cut_time
                                          : std::numeric_limits<float>::quiet_NaN();
              }
#endif
            }
          }
        }
      }
    }
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    state.pass_at_once = 0;
    state.pass_delayed = 0;
    state.pass_drawn = 0;
    state.pass_twice = 0;
  }
#endif
  {
    const PassGuard guard(&state.in_pass);
    state.pass(component);
  }
  if (state.pending.size() > 1u) {
    std::sort(state.pending.begin(), state.pending.end(), [](const Pending& left, const Pending& right) {
      return left.angle < right.angle;
    });
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    const std::string text = std::format(
        "at once {} delayed {} drawn {} view {}", state.pass_at_once, state.pass_delayed, state.pass_drawn,
        view_reason);
    ZoneText(text.data(), text.size());
    TracyPlot("Characters updated twice at cut", static_cast<int64_t>(state.pass_twice));
    TracyPlot("Characters waiting for update", static_cast<int64_t>(state.pending.size()));
  }
#endif
}

inline void __fastcall HookFullUpdate(uint8_t* toon, float delta) {
  if (!game_objects::IsGameThread()) {
    state.full_update(toon, delta);
    return;
  }
  if (!state.in_pass) {
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected && toon != nullptr) {
      if (state.normal_tick != state.tick_index) {
        state.normal_tick = state.tick_index;
        state.normal_count = 0u;
      }
      bool found = false;
      for (std::size_t i = 0u; i < state.normal_count; ++i) {
        if (state.normal_updates[i] == toon) {
          found = true;
          break;
        }
      }
      if (!found && state.normal_count < state.normal_updates.size()) {
        state.normal_updates[state.normal_count++] = toon;
      }
    }
#endif
    RemovePending(toon);
    state.full_update(toon, delta);
    return;
  }

  bool visible = true;
  bool drawn_by_view = false;
  float angle = 0.f;
  if (state.view_valid) {
    visible = false;
    if (toon == nullptr || !game_objects::IsUsable(toon)) {
      visible = true;
    } else {
      uint8_t* owner = nullptr;
      uint8_t* meshes = nullptr;
      int32_t mesh_count = 0;
      std::memcpy(&owner, toon + 0xA0, sizeof(owner));
      std::memcpy(&meshes, toon + 0xB8, sizeof(meshes));
      std::memcpy(&mesh_count, toon + 0xC0, sizeof(mesh_count));
      if (owner == nullptr || meshes == nullptr || mesh_count <= 0 || mesh_count > 64) {
        visible = true;
      } else {
        float min_angle = std::numeric_limits<float>::infinity();
        const auto test_sphere = [&](const float* center, float radius) -> bool {
          const float dx = center[0] - state.view_position[0];
          const float dy = center[1] - state.view_position[1];
          const float dz = center[2] - state.view_position[2];
          const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
          if (!std::isfinite(distance)) return false;
          if (distance <= radius + 500.f) return true;
          const float dot = (dx * state.view_forward[0] + dy * state.view_forward[1]
                             + dz * state.view_forward[2])
                            / distance;
          const float angle_rad = std::acos(std::clamp(dot, -1.f, 1.f));
          if (angle_rad < min_angle) min_angle = angle_rad;
          const float ratio = radius / distance;
          if (ratio >= 1.f) return true;
          return angle_rad <= state.view_half_angle + std::asin(ratio);
        };
        for (int32_t i = 0; i < mesh_count && !visible; ++i) {
          uint8_t* mesh = nullptr;
          std::memcpy(&mesh, meshes + static_cast<std::size_t>(i) * sizeof(mesh), sizeof(mesh));
          if (mesh == nullptr) {
            visible = true;
            break;
          }
          float bounds[7] = {};
          std::memcpy(bounds, mesh + 0x100, sizeof(bounds));
          if (!AllFinite(bounds, 7u) || bounds[6] <= 0.f) {
            visible = true;
            break;
          }
          if (test_sphere(bounds, bounds[6] * 1.5f + 100.f)) {
            visible = true;
            drawn_by_view = true;
          }
        }
        if (!visible) {
          uint8_t* root = nullptr;
          std::memcpy(&root, owner + 0x130, sizeof(root));
          if (root != nullptr) {
            float root_position[3] = {};
            std::memcpy(root_position, root + 0x1D0, sizeof(root_position));
            if (!AllFinite(root_position, 3u)) {
              visible = true;
            } else if (test_sphere(root_position, 200.f)) {
              visible = true;
              drawn_by_view = true;
            }
          }
        }
        if (!visible) {
          if (!std::isfinite(min_angle)) {
            visible = true;
          } else {
            angle = min_angle;
          }
        }
      }
    }
  }

  if (visible) {
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      ++state.pass_at_once;
      if (drawn_by_view) ++state.pass_drawn;
      if (state.normal_tick == state.tick_index) {
        for (std::size_t i = 0u; i < state.normal_count; ++i) {
          if (state.normal_updates[i] == toon) {
            ++state.pass_twice;
            break;
          }
        }
      }
    }
#endif
    RemovePending(toon);
    state.full_update(toon, delta);
    return;
  }

  int32_t index = 0;
  std::memcpy(&index, toon + 0x0C, sizeof(index));
  uint8_t* const item = game_objects::GetItem(toon);
  if (item == nullptr) {
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) ++state.pass_at_once;
#endif
    RemovePending(toon);
    state.full_update(toon, delta);
    return;
  }
  int32_t serial = 0;
  std::memcpy(&serial, item + 0x10, sizeof(serial));
  Pending* existing = nullptr;
  for (auto& entry : state.pending) {
    if (entry.component == toon) {
      existing = &entry;
      break;
    }
  }
  if (existing == nullptr && state.pending.size() >= MAX_PENDING) {
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) ++state.pass_at_once;
#endif
    RemovePending(toon);
    state.full_update(toon, delta);
    return;
  }
  if (existing != nullptr) {
    existing->index = index;
    existing->serial = serial;
    existing->angle = angle;
  } else {
    Pending entry = {};
    entry.component = toon;
    entry.index = index;
    entry.serial = serial;
    entry.angle = angle;
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) entry.cut_time = state.view_cut_time;
#endif
    state.pending.push_back(entry);
  }
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) ++state.pass_delayed;
#endif
}

inline void OnGameTick() {
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    ++state.tick_index;
  }
#endif
  if (state.pending.empty()) return;
  const auto process = [&]() {
    const bool run_all = options::update_visible_characters_first == 0.f;
    int processed = 0;
    while (!state.pending.empty() && (run_all || processed < 5)) {
      const Pending entry = state.pending.front();
      uint8_t* item = nullptr;
      if (entry.component != nullptr && entry.index >= 0) {
        item = game_objects::GetItemByIndex(entry.index);
      }
      bool valid = item != nullptr;
      if (valid) {
        uint8_t* object = nullptr;
        int32_t serial = 0;
        std::memcpy(&object, item, sizeof(object));
        std::memcpy(&serial, item + 0x10, sizeof(serial));
        valid = object == entry.component && serial == entry.serial;
      }
      if (valid) {
        valid = game_objects::IsUsable(entry.component);
      }
      if (valid) {
        uint8_t* world = nullptr;
        uint8_t* owner = nullptr;
        std::memcpy(&world, entry.component + 0xA8, sizeof(world));
        std::memcpy(&owner, entry.component + 0xA0, sizeof(owner));
        valid = world != nullptr && owner != nullptr && game_objects::IsUsable(owner);
      }
      if (!valid) {
        state.pending.erase(state.pending.begin());
#ifdef FATE_EXTRA_TRACY
        if (TracyIsConnected) {
          TracyPlot("Characters waiting for update", static_cast<int64_t>(state.pending.size()));
        }
#endif
        continue;
      }
      RemovePending(entry.component);
      uint8_t always_update = 0;
      std::memcpy(&always_update, entry.component + 0x1C0, 1);
      const uint8_t one = 1;
      std::memcpy(entry.component + 0x1C0, &one, 1);
      state.full_update(entry.component, 0.f);
      std::memcpy(entry.component + 0x1C0, &always_update, 1);
      ++processed;
    }
#ifdef FATE_EXTRA_TRACY
    if (TracyIsConnected) {
      TracyPlot("Characters waiting for update", static_cast<int64_t>(state.pending.size()));
    }
#endif
  };
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    ZoneScopedN("Update delayed characters");
    process();
  } else {
    process();
  }
#else
  process();
#endif
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    if (!game_objects::Initialize()) {
      renodx::utils::log::w(
          "fate-extra visible_characters: game objects unavailable; "
          "Update Visible Characters First unavailable.");
      return;
    }
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra visible_characters: main module .text section is unavailable; "
          "Update Visible Characters First unavailable.");
      return;
    }
    const uint8_t* const cutscene_tick =
        pattern_scan::FindUniquePattern(text.begin, text.size, CUTSCENE_TICK_PATTERN);
    if (cutscene_tick == nullptr) {
      renodx::utils::log::w(
          "fate-extra visible_characters: cutscene tick pattern not found; "
          "Update Visible Characters First unavailable.");
      return;
    }
    const uint8_t* const camera_manager = pattern_scan::ResolveCall(text, cutscene_tick + 0x7A);
    const uint8_t* const view_target_actor = pattern_scan::ResolveCall(text, cutscene_tick + 0x8D);
    const uint8_t* const pass_target = pattern_scan::ResolveCall(text, cutscene_tick + 0x2B3);
    if (camera_manager == nullptr || view_target_actor == nullptr || pass_target == nullptr) {
      renodx::utils::log::w(
          "fate-extra visible_characters: cutscene calls do not match; "
          "Update Visible Characters First unavailable.");
      return;
    }
    const uint8_t* const pass_pattern = pattern_scan::FindUniquePattern(text.begin, text.size, PASS_PATTERN);
    if (pass_pattern == nullptr || pass_pattern != pass_target) {
      renodx::utils::log::w(
          "fate-extra visible_characters: pass check does not match; "
          "Update Visible Characters First unavailable.");
      return;
    }
    const uint8_t* const full_update =
        pattern_scan::FindUniquePattern(text.begin, text.size, FULL_UPDATE_PATTERN);
    if (full_update == nullptr) {
      renodx::utils::log::w(
          "fate-extra visible_characters: full update pattern not found; "
          "Update Visible Characters First unavailable.");
      return;
    }
    const uint8_t* const rename =
        pattern_scan::FindUniquePattern(text.begin, text.size, game_objects::RENAME_PATTERN);
    const uint8_t* const cine_camera_view =
        pattern_scan::FindUniquePattern(text.begin, text.size, CINE_CAMERA_VIEW_PATTERN);
    const uint8_t* const cine_camera_tick =
        pattern_scan::FindUniquePattern(text.begin, text.size, CINE_CAMERA_TICK_PATTERN);
    const uint8_t* const toon_tick =
        pattern_scan::FindUniquePattern(text.begin, text.size, TOON_TICK_PATTERN);
    const uint8_t* const update_bounds =
        pattern_scan::FindUniquePattern(text.begin, text.size, UPDATE_BOUNDS_PATTERN);
    if (rename == nullptr || cine_camera_view == nullptr || cine_camera_tick == nullptr
        || toon_tick == nullptr || update_bounds == nullptr) {
      renodx::utils::log::w(
          "fate-extra visible_characters: one or more patterns were not found; "
          "Update Visible Characters First unavailable.");
      return;
    }
    const uint8_t* const cine_camera_component_view =
        pattern_scan::ResolveCall(text, cine_camera_view + 0x18);
    const uint8_t* const camera_view = pattern_scan::ResolveCall(text, cine_camera_view + 0x26);
    const uint8_t* const mesh_fill = pattern_scan::ResolveCall(text, toon_tick + 0x5F);
    if (cine_camera_component_view == nullptr || camera_view == nullptr || mesh_fill == nullptr) {
      renodx::utils::log::w(
          "fate-extra visible_characters: camera or mesh calls do not match; "
          "Update Visible Characters First unavailable.");
      return;
    }
    if (!pattern_scan::MatchesAll(text, rename, RENAME_CHECKS)
        || !pattern_scan::MatchesAll(text, view_target_actor, VIEW_TARGET_CHECKS)
        || !pattern_scan::MatchesAll(text, cine_camera_tick, CINE_CAMERA_TICK_CHECKS)
        || !pattern_scan::MatchesAll(text, camera_view, CAMERA_VIEW_CHECKS)
        || !pattern_scan::MatchesAll(text, cine_camera_component_view, CINE_CAMERA_VIEW_CHECKS)
        || !pattern_scan::MatchesAll(text, toon_tick, TOON_TICK_CHECKS)
        || !pattern_scan::MatchesAll(text, mesh_fill, MESH_FILL_CHECKS)
        || !pattern_scan::MatchesAll(text, full_update, FULL_UPDATE_CHECKS)
        || !pattern_scan::MatchesAll(text, update_bounds, UPDATE_BOUNDS_CHECKS)) {
      renodx::utils::log::w(
          "fate-extra visible_characters: character or camera fields do not match; "
          "Update Visible Characters First unavailable.");
      return;
    }
    state.camera_manager = reinterpret_cast<CameraManagerFn>(const_cast<uint8_t*>(camera_manager));
    state.view_target_actor =
        reinterpret_cast<ViewTargetActorFn>(const_cast<uint8_t*>(view_target_actor));
    state.pass = reinterpret_cast<PassFn>(const_cast<uint8_t*>(pass_target));
    state.full_update = reinterpret_cast<FullUpdateFn>(const_cast<uint8_t*>(full_update));
  }

  if (state.camera_manager == nullptr || state.view_target_actor == nullptr || state.pass == nullptr
      || state.full_update == nullptr) {
    return;
  }
  state.pending.reserve(MAX_PENDING);
  state.device = device;
  try {
    const std::array hooks = {
        renodx::utils::detour::Function(&state.pass, &HookPass),
        renodx::utils::detour::Function(&state.full_update, &HookFullUpdate),
    };
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.pass = nullptr;
    state.full_update = nullptr;
    state.camera_manager = nullptr;
    state.view_target_actor = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra visible_characters: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    if (state.pass != nullptr && state.full_update != nullptr) {
      const std::array hooks = {
          renodx::utils::detour::Function(&state.pass, &HookPass),
          renodx::utils::detour::Function(&state.full_update, &HookFullUpdate),
      };
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra visible_characters: hook removal failed: ", error.what());
    return;
  }
  state.pending.clear();
  state.in_pass = false;
  state.view_valid = false;
#ifdef FATE_EXTRA_TRACY
  state.tick_index = 0u;
  state.normal_tick = 0u;
  state.normal_count = 0u;
  state.drawn_early = 0u;
  state.pass_at_once = 0;
  state.pass_delayed = 0;
  state.pass_drawn = 0;
  state.pass_twice = 0;
  state.view_cut_time = 0.f;
#endif
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::visible_characters
