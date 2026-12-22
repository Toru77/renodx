#pragma once

#ifdef FATE_EXTRA_TRACY

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <string>

#include "./tracy_zones.hpp"

#include "./game_objects.hpp"
#include "./update_stats.hpp"
#include "./visible_characters.hpp"

namespace fate_extra::camera_stats {

struct State {
  uint8_t* view_target_actor = nullptr;
  bool blending = false;
  bool has_pov = false;
  float position[3] = {};
  float rotation[3] = {};
  float field_of_view = 0.f;
};
inline State state;

inline void OnGameTick() {
  if (!TracyIsConnected) {
    state.view_target_actor = nullptr;
    state.blending = false;
    state.has_pov = false;
    return;
  }
  uint8_t* const context = update_stats::state.last_actor;
  if (context == nullptr) return;
  uint8_t* const item = game_objects::GetItemByIndex(update_stats::state.last_actor_index);
  if (item == nullptr) return;
  uint8_t* item_object = nullptr;
  std::memcpy(&item_object, item, sizeof(item_object));
  const int32_t flags = std::atomic_ref<int32_t>(*reinterpret_cast<int32_t*>(item + 8))
                            .load(std::memory_order_acquire);
  if (item_object != context || (static_cast<uint32_t>(flags) & 0x30000000u) != 0u) return;
  if (visible_characters::state.camera_manager == nullptr) return;
  uint8_t* const manager = visible_characters::state.camera_manager(context, 0);
  if (manager == nullptr) return;

  uint8_t* view_target_actor = nullptr;
  std::memcpy(&view_target_actor, manager + 0x1010, sizeof(view_target_actor));
  uint8_t* blend_target = nullptr;
  std::memcpy(&blend_target, manager + 0x16E0, sizeof(blend_target));
  float position[3] = {};
  float rotation[3] = {};
  float field_of_view = 0.f;
  const uint8_t* const final_pov = manager + 0x1DE0 + 0x10;
  std::memcpy(position, final_pov, sizeof(position));
  std::memcpy(rotation, final_pov + 0x0C, sizeof(rotation));
  std::memcpy(&field_of_view, final_pov + 0x18, sizeof(field_of_view));
  if (!std::isfinite(position[0]) || !std::isfinite(position[1]) || !std::isfinite(position[2])
      || !std::isfinite(rotation[0]) || !std::isfinite(rotation[1]) || !std::isfinite(rotation[2])
      || !std::isfinite(field_of_view)) {
    return;
  }

  const bool blending = blend_target != nullptr;
  if (blending && !state.blending) {
    const std::string message = "Camera blend started";
    TracyMessage(message.data(), message.size());
  } else if (!blending && state.blending) {
    const std::string message = "Camera blend ended";
    TracyMessage(message.data(), message.size());
  }
  state.blending = blending;

  double moved = 0.0;
  float turned = 0.f;
  if (state.has_pov) {
    const double dx = static_cast<double>(position[0]) - state.position[0];
    const double dy = static_cast<double>(position[1]) - state.position[1];
    const double dz = static_cast<double>(position[2]) - state.position[2];
    moved = std::sqrt(dx * dx + dy * dy + dz * dz);
    const auto angle_delta = [](float previous, float current) {
      double delta = std::fmod(std::fabs(static_cast<double>(current) - previous), 360.0);
      if (delta > 180.0) delta = 360.0 - delta;
      return static_cast<float>(delta);
    };
    turned = std::max({
        angle_delta(state.rotation[0], rotation[0]),
        angle_delta(state.rotation[1], rotation[1]),
        angle_delta(state.rotation[2], rotation[2]),
    });
  }

  TracyPlot("Camera X", static_cast<double>(position[0]));
  TracyPlot("Camera Y", static_cast<double>(position[1]));
  TracyPlot("Camera Z", static_cast<double>(position[2]));
  TracyPlot("Camera yaw", static_cast<double>(rotation[1]));
  TracyPlot("Camera pitch", static_cast<double>(rotation[0]));
  TracyPlot("Field of view", static_cast<double>(field_of_view));
  TracyPlot("Camera distance moved", moved);

  const bool target_changed = view_target_actor != state.view_target_actor;
  if (target_changed || moved > 200.0 || static_cast<double>(turned) > 20.0) {
    std::string actor_class;
    std::string actor_name;
    if (view_target_actor != nullptr) {
      const void* class_object = nullptr;
      std::memcpy(&class_object, view_target_actor + 0x10, sizeof(class_object));
      actor_class = game_objects::ObjectName(class_object);
      actor_name = game_objects::ObjectName(view_target_actor);
    }
    const std::string message = std::format(
        "Camera cut: {}|{} {:.1f} {:.1f} {:.1f} {:.1f} {:.1f} {:.1f} fov {:.1f} moved {:.1f} turned {:.1f}",
        actor_class, actor_name, position[0], position[1], position[2], rotation[0], rotation[1],
        rotation[2], field_of_view, moved, turned);
    TracyMessage(message.data(), message.size());
  }

  state.view_target_actor = view_target_actor;
  state.has_pov = true;
  std::memcpy(state.position, position, sizeof(state.position));
  std::memcpy(state.rotation, rotation, sizeof(state.rotation));
  state.field_of_view = field_of_view;
}

}  // namespace fate_extra::camera_stats

#endif
