#pragma once

#ifdef FATE_EXTRA_TRACY

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <string>
#include <unordered_map>
#include <vector>

#include <include/reshade.hpp>
#include "./tracy_zones.hpp"

#include "../../utils/detour.hpp"
#include "../../utils/log.hpp"
#include "./game_objects.hpp"
#include "./pattern_scan.hpp"

namespace fate_extra::map_part_stats {

using FlushLevelStreaming = void(__fastcall*)(uint8_t* world, uint8_t type);
using AddToWorld = void(__fastcall*)(uint8_t* world, uint8_t* level, const void* transform, bool time_limited);
using HideMap = uint64_t(__fastcall*)(uint8_t* manager, uint8_t* level);
using ShowActors = uint64_t(__fastcall*)(uint8_t* manager, uint8_t* level);

struct PartEntry {
  uint8_t state = 0u;
  uint8_t target = 0u;
  uint8_t flags = 0u;
  uint8_t level_flags = 0u;
  uint8_t* level = nullptr;
};

struct State {
  FlushLevelStreaming flush_level_streaming = nullptr;
  AddToWorld add_to_world = nullptr;
  HideMap hide_map = nullptr;
  ShowActors show_actors = nullptr;
  reshade::api::device* device = nullptr;
  bool installed = false;
  bool connected = false;
  std::unordered_map<uint8_t*, PartEntry> parts;
  uint8_t* being_added = nullptr;
  uint8_t* being_removed = nullptr;
};
inline State state;

inline constexpr std::array<int, 36> FLUSH_LEVEL_STREAMING_PATTERN = {
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0x81, 0xE8, 0x05, 0x00,
    0x00, 0x0F, 0xB6, 0xFA, 0x48, 0x8B, 0xD9, 0x3A, 0xD0, 0x0F, 0x84, 0x09, 0x01, 0x00, 0x00, 0x3C,
    0x01, 0x0F, 0x84, 0x01,
};

inline constexpr std::array<int, 36> ADD_TO_WORLD_PATTERN = {
    0x48, 0x89, 0x54, 0x24, 0x10, 0x55, 0x53, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x8D, 0x6C, 0x24, 0xD9, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xF1, 0x0F,
    0x29, 0x7C, 0x24, 0x70,
};

inline constexpr std::array<int, 48> HIDE_MAP_PATTERN = {
    0x40, 0x53, 0x55, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xEA, 0x4C, 0x8B, 0xF9, 0x48,
    0x85, 0xD2, 0x0F, 0x84, 0x66, 0x01, 0x00, 0x00, 0x48, 0x8D, 0x4C, 0x24, 0x60, 0xE8, 0x1E, 0xF6,
    0x6E, 0x00, 0x4C, 0x8B, 0x44, 0x24, 0x60, 0x48, 0x8D, 0x54, 0x24, 0x58, 0x49, 0x8D, 0x4F, 0x40,
};

inline constexpr std::array<int, 48> SHOW_ACTORS_PATTERN = {
    0x40, 0x56, 0x41, 0x55, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x4C, 0x8B, 0xEA, 0x48, 0x8B, 0xF1,
    0x48, 0x85, 0xD2, 0x0F, 0x84, 0x9F, 0x03, 0x00, 0x00, 0x48, 0x8D, 0x4C, 0x24, 0x70, 0xE8, 0x3D,
    0xBC, 0x6D, 0x00, 0x4C, 0x8B, 0x44, 0x24, 0x70, 0x4C, 0x8D, 0x76, 0x40, 0x49, 0x8B, 0xCE, 0x48,
};

inline std::string LevelName(const uint8_t* level) {
  if (level == nullptr) return {};
  uint8_t* world = nullptr;
  std::memcpy(&world, level + 0x20, sizeof(world));
  if (world == nullptr) return {};
  uint8_t* package = nullptr;
  std::memcpy(&package, world + 0x20, sizeof(package));
  if (package == nullptr) return {};
  return game_objects::ObjectName(package);
}

inline int32_t MissingCount(const uint8_t* world) {
  if (world == nullptr) return 0;
  uint8_t** levels = nullptr;
  int32_t count = 0;
  std::memcpy(&levels, world + 0x88, sizeof(levels));
  std::memcpy(&count, world + 0x90, sizeof(count));
  if (levels == nullptr || count <= 0) return 0;
  int32_t missing = 0;
  for (int32_t i = 0; i < count; ++i) {
    uint8_t* streaming = nullptr;
    std::memcpy(&streaming, levels + i, sizeof(streaming));
    if (streaming == nullptr) continue;
    uint8_t target = 0u;
    std::memcpy(&target, streaming + 0xB9, sizeof(target));
    if (target != 3u) continue;
    uint8_t* level = nullptr;
    std::memcpy(&level, streaming + 0x128, sizeof(level));
    if (level == nullptr) continue;
    uint8_t level_flags = 0u;
    std::memcpy(&level_flags, level + 0x1F4, sizeof(level_flags));
    if ((level_flags & 0x20u) == 0u) {
      ++missing;
    }
  }
  return missing;
}

inline void Clear() {
  state.parts.clear();
  state.being_added = nullptr;
  state.being_removed = nullptr;
  state.connected = false;
}

inline bool IsRecording() {
  if (TracyIsConnected) {
    if (!state.connected) {
      Clear();
      state.connected = true;
    }
    return true;
  }
  if (state.connected) {
    Clear();
  }
  return false;
}

inline void __fastcall HookFlushLevelStreaming(uint8_t* world, uint8_t type) {
  if (!IsRecording()) {
    state.flush_level_streaming(world, type);
    return;
  }
  ZoneScopedN("Finish map switch");
  const int32_t before = MissingCount(world);
  state.flush_level_streaming(world, type);
  const int32_t after = MissingCount(world);
  const std::string text = std::format(
      "type {}, missing before {}, missing after {}",
      static_cast<unsigned int>(type), before, after);
  ZoneText(text.data(), text.size());
}

inline void __fastcall HookAddToWorld(
    uint8_t* world, uint8_t* level, const void* transform, bool time_limited) {
  if (!IsRecording()) {
    state.add_to_world(world, level, transform, time_limited);
    return;
  }
  const std::string name = LevelName(level);
  uint8_t* slot = nullptr;
  if (world != nullptr) {
    std::memcpy(&slot, world + 0xD0, sizeof(slot));
  }
  const std::string slot_text =
      slot == nullptr ? std::string("slot free") : std::format("slot taken by {}", LevelName(slot));
  ZoneScopedN("Add map part");
  state.add_to_world(world, level, transform, time_limited);
  uint8_t level_flags = 0u;
  if (level != nullptr) {
    std::memcpy(&level_flags, level + 0x1F4, sizeof(level_flags));
  }
  const bool visible_after = (level_flags & 0x20u) != 0u;
  const std::string text =
      name.empty()
          ? std::format(
                "time limited {}, visible after {}, {}",
                time_limited ? 1 : 0, visible_after ? 1 : 0, slot_text)
          : std::format(
                "{}, time limited {}, visible after {}, {}",
                name, time_limited ? 1 : 0, visible_after ? 1 : 0, slot_text);
  ZoneText(text.data(), text.size());
}

inline uint64_t __fastcall HookHideMap(uint8_t* manager, uint8_t* level) {
  if (!IsRecording()) return state.hide_map(manager, level);
  const std::string name = LevelName(level);
  ZoneScopedN("Hide map actors");
  if (!name.empty()) {
    ZoneText(name.data(), name.size());
  }
  return state.hide_map(manager, level);
}

inline uint64_t __fastcall HookShowActors(uint8_t* manager, uint8_t* level) {
  if (!IsRecording()) return state.show_actors(manager, level);
  const std::string name = LevelName(level);
  ZoneScopedN("Show map actors");
  if (!name.empty()) {
    ZoneText(name.data(), name.size());
  }
  return state.show_actors(manager, level);
}

inline void OnMapsUpdated(uint8_t* world, const char* source) {
  if (!IsRecording()) return;
  if (world == nullptr) return;

  static constexpr std::array<const char*, 8> STATE_NAMES = {
      "removed", "unloaded", "failed", "loading",
      "loaded hidden", "being added", "visible", "being hidden",
  };
  const auto state_name = [](uint8_t value) -> std::string {
    if (value < STATE_NAMES.size()) return STATE_NAMES[value];
    return std::to_string(value);
  };
  static constexpr std::array<const char*, 4> TARGET_NAMES = {
      "unloaded", "unloaded and removed", "loaded hidden", "visible",
  };
  const auto target_name = [](uint8_t value) -> std::string {
    if (value < TARGET_NAMES.size()) return TARGET_NAMES[value];
    return std::to_string(value);
  };

  uint8_t** streaming_levels = nullptr;
  int32_t level_count = 0;
  std::memcpy(&streaming_levels, world + 0x88, sizeof(streaming_levels));
  std::memcpy(&level_count, world + 0x90, sizeof(level_count));

  int32_t visible_parts = 0;
  if (streaming_levels != nullptr && level_count > 0) {
    for (int32_t i = 0; i < level_count; ++i) {
      uint8_t* streaming = nullptr;
      std::memcpy(&streaming, streaming_levels + i, sizeof(streaming));
      if (streaming == nullptr) continue;
      uint8_t part_state = 0u;
      uint8_t target_state = 0u;
      uint8_t flags = 0u;
      uint8_t* level = nullptr;
      std::memcpy(&part_state, streaming + 0xB8, sizeof(part_state));
      std::memcpy(&target_state, streaming + 0xB9, sizeof(target_state));
      std::memcpy(&flags, streaming + 0xBA, sizeof(flags));
      std::memcpy(&level, streaming + 0x128, sizeof(level));
      uint8_t level_flags = 0u;
      if (level != nullptr) {
        std::memcpy(&level_flags, level + 0x1F4, sizeof(level_flags));
      }
      const uint8_t tracked_level_flags = static_cast<uint8_t>(level_flags & 0x21u);
      const bool visible = (tracked_level_flags & 0x20u) != 0u;
      const bool lighting_part = (tracked_level_flags & 0x01u) != 0u;
      const bool should_be_visible = (flags & 0x08u) != 0u;
      const bool block = (flags & 0x80u) != 0u;
      if (visible) {
        ++visible_parts;
      }
      const auto found = state.parts.find(streaming);
      const bool is_new = found == state.parts.end();
      const uint8_t previous_state = is_new ? 0u : found->second.state;
      const bool changed = is_new
                           || found->second.state != part_state
                           || found->second.target != target_state
                           || found->second.flags != flags
                           || found->second.level != level
                           || found->second.level_flags != tracked_level_flags;
      if (changed) {
        std::string name = level == nullptr
                               ? game_objects::NameText(streaming + 0x50)
                               : LevelName(level);
        if (name.empty() || name == "None") {
          name = game_objects::ObjectName(streaming);
        }
        const std::string message = std::format(
            "Map part {}: state {} -> {}, target {}, visible {}, lighting part {}, "
            "should be visible {}, block {}, by {}",
            name, state_name(previous_state), state_name(part_state), target_name(target_state),
            visible ? 1 : 0, lighting_part ? 1 : 0, should_be_visible ? 1 : 0,
            block ? 1 : 0, source != nullptr ? source : "");
        TracyMessage(message.data(), message.size());
      }
      const PartEntry entry = {
          .state = part_state,
          .target = target_state,
          .flags = flags,
          .level_flags = tracked_level_flags,
          .level = level,
      };
      if (is_new) {
        state.parts.emplace(streaming, entry);
      } else {
        found->second = entry;
      }
    }
  }

  for (auto it = state.parts.begin(); it != state.parts.end();) {
    bool still_present = false;
    if (streaming_levels != nullptr && level_count > 0) {
      for (int32_t i = 0; i < level_count; ++i) {
        uint8_t* streaming = nullptr;
        std::memcpy(&streaming, streaming_levels + i, sizeof(streaming));
        if (streaming == it->first) {
          still_present = true;
          break;
        }
      }
    }
    if (still_present) {
      ++it;
    } else {
      it = state.parts.erase(it);
    }
  }

  TracyPlot("Map parts visible", static_cast<int64_t>(visible_parts));
  TracyPlot("Map parts missing", static_cast<int64_t>(MissingCount(world)));

  uint8_t* being_added = nullptr;
  std::memcpy(&being_added, world + 0xD0, sizeof(being_added));
  if (being_added != state.being_added) {
    state.being_added = being_added;
    const std::string message = being_added == nullptr
                                    ? std::string("Map part being added: none")
                                    : std::format("Map part being added: {}", LevelName(being_added));
    TracyMessage(message.data(), message.size());
  }
  uint8_t* being_removed = nullptr;
  std::memcpy(&being_removed, world + 0xD8, sizeof(being_removed));
  if (being_removed != state.being_removed) {
    state.being_removed = being_removed;
    const std::string message = being_removed == nullptr
                                    ? std::string("Map part being removed: none")
                                    : std::format("Map part being removed: {}", LevelName(being_removed));
    TracyMessage(message.data(), message.size());
  }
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
          "fate-extra map_part_stats: main module .text section is unavailable; "
          "map part stats unavailable.");
      return;
    }
    const uint8_t* const flush_level_streaming =
        pattern_scan::FindUniquePattern(text.begin, text.size, FLUSH_LEVEL_STREAMING_PATTERN);
    if (flush_level_streaming == nullptr) {
      renodx::utils::log::w(
          "fate-extra map_part_stats: flush level streaming pattern not found; "
          "Finish map switch zone unavailable.");
    } else {
      state.flush_level_streaming =
          reinterpret_cast<FlushLevelStreaming>(const_cast<uint8_t*>(flush_level_streaming));
    }
    const uint8_t* const add_to_world =
        pattern_scan::FindUniquePattern(text.begin, text.size, ADD_TO_WORLD_PATTERN);
    if (add_to_world == nullptr) {
      renodx::utils::log::w(
          "fate-extra map_part_stats: add to world pattern not found; Add map part zone unavailable.");
    } else {
      state.add_to_world = reinterpret_cast<AddToWorld>(const_cast<uint8_t*>(add_to_world));
    }
    const uint8_t* const hide_map =
        pattern_scan::FindUniquePattern(text.begin, text.size, HIDE_MAP_PATTERN);
    if (hide_map == nullptr) {
      renodx::utils::log::w(
          "fate-extra map_part_stats: hide map pattern not found; Hide map actors zone unavailable.");
    } else {
      state.hide_map = reinterpret_cast<HideMap>(const_cast<uint8_t*>(hide_map));
    }
    const uint8_t* const show_actors =
        pattern_scan::FindUniquePattern(text.begin, text.size, SHOW_ACTORS_PATTERN);
    if (show_actors == nullptr) {
      renodx::utils::log::w(
          "fate-extra map_part_stats: show actors pattern not found; Show map actors zone unavailable.");
    } else {
      state.show_actors = reinterpret_cast<ShowActors>(const_cast<uint8_t*>(show_actors));
    }
  }

  std::vector<renodx::utils::detour::Function> hooks;
  if (state.flush_level_streaming != nullptr) {
    hooks.emplace_back(&state.flush_level_streaming, &HookFlushLevelStreaming);
  }
  if (state.add_to_world != nullptr) {
    hooks.emplace_back(&state.add_to_world, &HookAddToWorld);
  }
  if (state.hide_map != nullptr) {
    hooks.emplace_back(&state.hide_map, &HookHideMap);
  }
  if (state.show_actors != nullptr) {
    hooks.emplace_back(&state.show_actors, &HookShowActors);
  }
  if (hooks.empty()) return;
  state.device = device;
  try {
    renodx::utils::detour::Install(hooks);
    state.installed = true;
  } catch (const std::exception& error) {
    state.flush_level_streaming = nullptr;
    state.add_to_world = nullptr;
    state.hide_map = nullptr;
    state.show_actors = nullptr;
    state.device = nullptr;
    Clear();
    renodx::utils::log::e("fate-extra map_part_stats: hook installation failed: ", error.what());
  }
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  try {
    std::vector<renodx::utils::detour::Function> hooks;
    if (state.flush_level_streaming != nullptr) {
      hooks.emplace_back(&state.flush_level_streaming, &HookFlushLevelStreaming);
    }
    if (state.add_to_world != nullptr) {
      hooks.emplace_back(&state.add_to_world, &HookAddToWorld);
    }
    if (state.hide_map != nullptr) {
      hooks.emplace_back(&state.hide_map, &HookHideMap);
    }
    if (state.show_actors != nullptr) {
      hooks.emplace_back(&state.show_actors, &HookShowActors);
    }
    if (!hooks.empty()) {
      renodx::utils::detour::Uninstall(hooks);
    }
  } catch (const std::exception& error) {
    renodx::utils::log::e("fate-extra map_part_stats: hook removal failed: ", error.what());
    return;
  }
  // The pattern scan runs once per process, so keep the targets for the next device.
  Clear();
  state.device = nullptr;
  state.installed = false;
}

}  // namespace fate_extra::map_part_stats

#endif
