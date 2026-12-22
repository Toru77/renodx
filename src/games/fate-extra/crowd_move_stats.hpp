#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./material_rebuild_stats.hpp"
#include "./pattern_scan.hpp"
#include "./visible_characters.hpp"

namespace fate_extra::crowd_move_stats {

using PerformMovement = void(__fastcall*)(uint8_t* component, float seconds);
using StartPhysics = void(__fastcall*)(uint8_t* component, float seconds, int32_t iterations);
using AdjustFloor = void(__fastcall*)(uint8_t* component);

inline constexpr std::size_t MAX_CHARACTERS = 64u;

struct Character {
  bool used = false;
  uint8_t* component = nullptr;
  int32_t object_index = 0;
  uint64_t last_use = 0u;
  std::string name;
  std::string class_name;
  bool sequencer = false;
  float first_position[3] = {};
  float last_end_position[3] = {};
  float position[3] = {};
  uint64_t last_tick = 0u;
  bool has_tick = false;
  uint32_t ticks = 0u;
  uint32_t window_target = 60u;
  uint32_t root_motion_ticks = 0u;
  double step_asked = 0.0;
  double step_moved = 0.0;
  double moved_from_outside = 0.0;
  float floor_min = 0.0f;
  float floor_max = 0.0f;
  bool has_floor = false;
  uint32_t floor_fixes = 0u;
  double floor_asked = 0.0;
  double floor_moved = 0.0;
  int32_t floor_changes = 0;
  int32_t overlap_changes = 0;
  int32_t last_floor_object = -1;
  bool has_last_floor = false;
  int64_t last_overlap = 0;
  bool has_last_overlap = false;
  uint8_t mode = 0u;
  uint64_t physics_tick = 0u;
  bool has_physics_tick = false;
};

struct State {
  PerformMovement perform_movement = nullptr;
  StartPhysics start_physics = nullptr;
  AdjustFloor adjust_floor = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  std::array<Character, MAX_CHARACTERS> characters = {};
  Character* current = nullptr;
  uint64_t use_counter = 0u;
};
inline State state;

inline constexpr std::array<int, 40> PERFORM_MOVEMENT_PATTERN = {
    0x40, 0x55, 0x53, 0x41, 0x55, 0x48, 0x8D, 0xAC, 0x24, 0xA0, 0xFC, 0xFF, 0xFF, 0x48, 0x81, 0xEC,
    0x60, 0x04, 0x00, 0x00, 0x0F, 0x29, 0xB4, 0x24, 0x30, 0x04, 0x00, 0x00, 0x48, 0x8B, 0x05, -1,
    -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89,
};

inline constexpr std::array<int, 40> START_PHYSICS_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x0F, 0x29, 0x74, 0x24, 0x20, 0x41,
    0x8B, 0xF8, 0x0F, 0x28, 0xF1, 0x48, 0x8B, 0xD9, 0x0F, 0x2F, 0x35, -1, -1, -1, -1, 0x0F,
    0x82, -1, -1, -1, -1, 0x44, 0x3B, 0x81,
};

inline constexpr std::array<int, 39> ADJUST_FLOOR_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x81, 0xEC, 0x50, 0x01, 0x00, 0x00, 0x48, 0x8B, 0xD9,
    0x8B, 0x89, 0x00, 0x03, 0x00, 0x00, 0x8B, 0xC1, 0x83, 0xE0, 0x03, 0x3C, 0x03, 0x0F, 0x85, -1,
    -1, -1, -1, 0xF3, 0x0F, 0x10, 0x0D,
};

inline void ReadPosition(const uint8_t* component, float* position) {
  position[0] = 0.0f;
  position[1] = 0.0f;
  position[2] = 0.0f;
  const uint8_t* updated = nullptr;
  std::memcpy(&updated, component + 0xB0, sizeof(updated));
  if (updated != nullptr) {
    std::memcpy(position, updated + 0x1D0, sizeof(float) * 3u);
  }
}

inline double Distance(const float* first, const float* second) {
  const double dx = static_cast<double>(first[0]) - static_cast<double>(second[0]);
  const double dy = static_cast<double>(first[1]) - static_cast<double>(second[1]);
  const double dz = static_cast<double>(first[2]) - static_cast<double>(second[2]);
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

inline void __fastcall HookPerformMovement(uint8_t* component, float seconds) {
  if (!game_objects::IsGameThread() || !TracyIsConnected || component == nullptr) {
    state.perform_movement(component, seconds);
    return;
  }
  const uint64_t tick = visible_characters::state.tick_index;
  int32_t object_index = 0;
  std::memcpy(&object_index, component + 0x0C, sizeof(object_index));
  Character* character = nullptr;
  for (Character& candidate : state.characters) {
    if (candidate.used && candidate.component == component && candidate.object_index == object_index) {
      character = &candidate;
      break;
    }
  }
  float start_position[3] = {};
  ReadPosition(component, start_position);
  if (character == nullptr) {
    std::size_t chosen = 0u;
    uint64_t oldest_use = 0u;
    bool have_oldest = false;
    for (std::size_t i = 0u; i < state.characters.size(); ++i) {
      if (!state.characters[i].used) {
        chosen = i;
        break;
      }
      if (!have_oldest || state.characters[i].last_use < oldest_use) {
        oldest_use = state.characters[i].last_use;
        chosen = i;
        have_oldest = true;
      }
    }
    Character& slot = state.characters[chosen];
    slot = Character{};
    slot.used = true;
    slot.component = component;
    slot.object_index = object_index;
    const uint8_t* actor = nullptr;
    std::memcpy(&actor, component + 0x150, sizeof(actor));
    if (actor != nullptr) {
      slot.name = game_objects::ObjectName(actor);
      const uint8_t* class_object = nullptr;
      std::memcpy(&class_object, actor + 0x10, sizeof(class_object));
      slot.class_name = game_objects::ObjectName(class_object);
      const uint64_t sequencer_name = game_objects::MakeName(L"SequencerActor");
      if (sequencer_name != 0u) {
        const uint8_t* tags = nullptr;
        int32_t tag_count = 0;
        std::memcpy(&tags, actor + 0x170, sizeof(tags));
        std::memcpy(&tag_count, actor + 0x178, sizeof(tag_count));
        if (tags != nullptr && tag_count > 0) {
          for (int32_t i = 0; i < tag_count; ++i) {
            uint64_t tag = 0u;
            std::memcpy(&tag, tags + static_cast<std::size_t>(i) * sizeof(tag), sizeof(tag));
            if (tag == sequencer_name) {
              slot.sequencer = true;
              break;
            }
          }
        }
      }
    }
    slot.window_target = 30u + static_cast<uint32_t>(chosen);
    std::memcpy(slot.first_position, start_position, sizeof(start_position));
    std::memcpy(slot.last_end_position, start_position, sizeof(start_position));
    std::memcpy(slot.position, start_position, sizeof(start_position));
    character = &slot;
  }
  character->last_use = ++state.use_counter;

  Character* const previous_current = state.current;
  state.current = character;
  state.perform_movement(component, seconds);
  state.current = previous_current;

  float end_position[3] = {};
  ReadPosition(component, end_position);
  character->moved_from_outside += Distance(start_position, character->last_end_position);
  character->step_moved += Distance(start_position, end_position);
  std::memcpy(character->last_end_position, end_position, sizeof(end_position));
  std::memcpy(character->position, end_position, sizeof(end_position));

  if (!character->has_tick || character->last_tick != tick) {
    character->last_tick = tick;
    character->has_tick = true;
    ++character->ticks;
  }

  int32_t floor_object = 0;
  std::memcpy(&floor_object, component + 0x37C, sizeof(floor_object));
  if (character->has_last_floor && character->last_floor_object != floor_object) {
    ++character->floor_changes;
  }
  character->last_floor_object = floor_object;
  character->has_last_floor = true;

  int64_t overlap_value = 0;
  const uint8_t* updated = nullptr;
  std::memcpy(&updated, component + 0xB0, sizeof(updated));
  if (updated != nullptr) {
    int32_t count = 0;
    const uint8_t* list = nullptr;
    std::memcpy(&count, updated + 0x368, sizeof(count));
    std::memcpy(&list, updated + 0x360, sizeof(list));
    overlap_value = count;
    if (list != nullptr && count > 0) {
      const int32_t limit = std::min(count, 64);
      for (int32_t i = 0; i < limit; ++i) {
        int32_t index = 0;
        std::memcpy(&index, list + static_cast<std::size_t>(i) * 0x8C + 0x74, sizeof(index));
        overlap_value += index;
      }
    }
  }
  if (character->has_last_overlap && character->last_overlap != overlap_value) {
    ++character->overlap_changes;
  }
  character->last_overlap = overlap_value;
  character->has_last_overlap = true;

  if (character->ticks >= character->window_target) {
    const uint8_t* actor = nullptr;
    std::memcpy(&actor, component + 0x150, sizeof(actor));
    std::string drawn = "?";
    if (actor != nullptr && material_rebuild_stats::state.was_recently_rendered != nullptr) {
      drawn = material_rebuild_stats::state.was_recently_rendered(const_cast<uint8_t*>(actor), 0.2f)
                  ? "1"
                  : "0";
    }
    const double drift = Distance(character->first_position, character->position);
    std::string text = std::format(
        "Crowd move | {} | {} | sequencer {} | mode {} | drawn {} | ticks {} | root motion {} | "
        "step asked {:.4f} | step moved {:.4f} | moved from outside {:.4f} | position {:.3f} {:.3f} {:.3f} | "
        "drift {:.3f} | floor {:.3f}..{:.3f} | floor fixes {} asked {:.4f} moved {:.4f} | "
        "floor changes {} | overlap changes {}",
        character->name, character->class_name, character->sequencer ? 1 : 0,
        static_cast<unsigned>(character->mode), drawn, character->ticks, character->root_motion_ticks,
        character->step_asked, character->step_moved, character->moved_from_outside,
        character->position[0], character->position[1], character->position[2], drift,
        character->floor_min, character->floor_max, character->floor_fixes, character->floor_asked,
        character->floor_moved, character->floor_changes, character->overlap_changes);
    if (text.size() > 4000u) {
      text.resize(4000u);
    }
    TracyMessage(text.data(), text.size());
    character->ticks = 0u;
    character->window_target = 60u;
    character->root_motion_ticks = 0u;
    character->step_asked = 0.0;
    character->step_moved = 0.0;
    character->moved_from_outside = 0.0;
    character->floor_min = 0.0f;
    character->floor_max = 0.0f;
    character->has_floor = false;
    character->floor_fixes = 0u;
    character->floor_asked = 0.0;
    character->floor_moved = 0.0;
    character->floor_changes = 0;
    character->overlap_changes = 0;
  }
}

inline void __fastcall HookStartPhysics(uint8_t* component, float seconds, int32_t iterations) {
  if (!game_objects::IsGameThread() || !TracyIsConnected || component == nullptr
      || state.current == nullptr || state.current->component != component) {
    state.start_physics(component, seconds, iterations);
    return;
  }
  Character& character = *state.current;
  const uint64_t tick = visible_characters::state.tick_index;
  if (iterations == 0 && (!character.has_physics_tick || character.physics_tick != tick)) {
    character.physics_tick = tick;
    character.has_physics_tick = true;
    uint8_t root_motion = 0u;
    std::memcpy(&root_motion, component + 0xA90, sizeof(root_motion));
    if (root_motion != 0u) {
      ++character.root_motion_ticks;
    }
    std::memcpy(&character.mode, component + 0x170, sizeof(character.mode));
    float velocity[3] = {};
    std::memcpy(velocity, component + 0xC4, sizeof(velocity));
    const double speed =
        std::sqrt(static_cast<double>(velocity[0]) * velocity[0] + static_cast<double>(velocity[1]) * velocity[1]
                  + static_cast<double>(velocity[2]) * velocity[2]);
    character.step_asked += speed * static_cast<double>(seconds);
  }
  state.start_physics(component, seconds, iterations);
}

inline void __fastcall HookAdjustFloor(uint8_t* component) {
  if (!game_objects::IsGameThread() || !TracyIsConnected || component == nullptr
      || state.current == nullptr || state.current->component != component) {
    state.adjust_floor(component);
    return;
  }
  uint32_t flags = 0u;
  std::memcpy(&flags, component + 0x300, sizeof(flags));
  if ((flags & 3u) != 3u) {
    state.adjust_floor(component);
    return;
  }
  float distance = 0.0f;
  std::memcpy(&distance, component + 0x304, sizeof(distance));
  if ((flags & 4u) != 0u) {
    float line_distance = 0.0f;
    std::memcpy(&line_distance, component + 0x308, sizeof(line_distance));
    if (distance < 1.9f) {
      if (line_distance >= 1.9f) {
        state.adjust_floor(component);
        return;
      }
      distance = line_distance;
    } else {
      distance = line_distance;
    }
  }
  Character& character = *state.current;
  if (character.has_floor) {
    character.floor_min = std::min(character.floor_min, distance);
    character.floor_max = std::max(character.floor_max, distance);
  } else {
    character.floor_min = distance;
    character.floor_max = distance;
    character.has_floor = true;
  }
  if (distance >= 1.9f && distance <= 2.4f) {
    state.adjust_floor(component);
    return;
  }
  ++character.floor_fixes;
  character.floor_asked += std::fabs(2.15 - static_cast<double>(distance));
  float before[3] = {};
  ReadPosition(component, before);
  state.adjust_floor(component);
  float after[3] = {};
  ReadPosition(component, after);
  character.floor_moved += std::fabs(static_cast<double>(after[2]) - static_cast<double>(before[2]));
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) return;
  if (state.installed) return;

  game_objects::Initialize();
  static bool scanned = false;
  if (!scanned) {
    scanned = true;
    const auto text = pattern_scan::GetMainModuleText();
    if (text.status != pattern_scan::MainModuleTextStatus::OK) {
      renodx::utils::log::w(
          "fate-extra crowd_move_stats: main module .text section is unavailable; crowd move stats unavailable.");
      return;
    }
    const uint8_t* const perform_movement =
        pattern_scan::FindUniquePattern(text.begin, text.size, PERFORM_MOVEMENT_PATTERN);
    if (perform_movement == nullptr) {
      renodx::utils::log::w(
          "fate-extra crowd_move_stats: perform movement pattern not found; crowd move measurement unavailable.");
    } else {
      state.perform_movement = reinterpret_cast<PerformMovement>(const_cast<uint8_t*>(perform_movement));
    }
    const uint8_t* const start_physics =
        pattern_scan::FindUniquePattern(text.begin, text.size, START_PHYSICS_PATTERN);
    if (start_physics == nullptr) {
      renodx::utils::log::w(
          "fate-extra crowd_move_stats: start physics pattern not found; step measurement unavailable.");
    } else {
      state.start_physics = reinterpret_cast<StartPhysics>(const_cast<uint8_t*>(start_physics));
    }
    const uint8_t* const adjust_floor =
        pattern_scan::FindUniquePattern(text.begin, text.size, ADJUST_FLOOR_PATTERN);
    if (adjust_floor == nullptr) {
      renodx::utils::log::w(
          "fate-extra crowd_move_stats: adjust floor pattern not found; floor correction measurement unavailable.");
    } else {
      state.adjust_floor = reinterpret_cast<AdjustFloor>(const_cast<uint8_t*>(adjust_floor));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.perform_movement != nullptr) {
    hooks.emplace_back(&state.perform_movement, &HookPerformMovement);
  }
  if (state.start_physics != nullptr) {
    hooks.emplace_back(&state.start_physics, &HookStartPhysics);
  }
  if (state.adjust_floor != nullptr) {
    hooks.emplace_back(&state.adjust_floor, &HookAdjustFloor);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.perform_movement = nullptr;
    state.start_physics = nullptr;
    state.adjust_floor = nullptr;
    state.device = nullptr;
    renodx::utils::log::e("fate-extra crowd_move_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.perform_movement != nullptr) {
      hooks.emplace_back(&state.perform_movement, &HookPerformMovement);
    }
    if (state.start_physics != nullptr) {
      hooks.emplace_back(&state.start_physics, &HookStartPhysics);
    }
    if (state.adjust_floor != nullptr) {
      hooks.emplace_back(&state.adjust_floor, &HookAdjustFloor);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra crowd_move_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  state.current = nullptr;
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::crowd_move_stats

#endif
