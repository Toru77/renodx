#pragma once

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "../../utils/log.hpp"
#include "./lighting_updates.hpp"
#include "./pattern_scan.hpp"
#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#include "./map_part_stats.hpp"
#endif

namespace fate_extra::lighting_part_first {

using namespace std::string_view_literals;

struct State {
  bool available = false;
};
inline State state;

inline constexpr std::array<pattern_scan::ByteCheck, 1> HIDE_MAP_CHECKS = {{
    {.offset = 0x44, .bytes = "\x49\x8B\x84\x24\xD0\x00\x00\x00"sv},  // UWorld level being made visible
}};

inline constexpr std::array<pattern_scan::ByteCheck, 4> UPDATE_MAPS_CHECKS = {{
    {.offset = 0x3D, .bytes = "\xFF\x85\xB8\x00\x00\x00"sv},  // UWorld lock count
    {.offset = 0x43, .bytes = "\x8B\xB5\xA0\x00\x00\x00"sv},  // UWorld streaming level count
    {.offset = 0x49, .bytes = "\x83\xEE\x01"sv},  // list walked from the last entry
    {.offset = 0x70, .bytes = "\x48\x8B\x85\x98\x00\x00\x00"sv},  // UWorld streaming level list
}};

inline constexpr std::array<pattern_scan::ByteCheck, 7> STREAMING_LEVEL_CHECKS = {{
    {.offset = 0x3F, .bytes = "\x0F\xB6\x83\xB8\x00\x00\x00"sv},  // ULevelStreaming current state
    {.offset = 0x7A, .bytes = "\x48\x8B\x93\x28\x01\x00\x00"sv},  // ULevelStreaming loaded level
    {.offset = 0x195, .bytes = "\xC6\x83\xB8\x00\x00\x00\x04"sv},  // ULevelStreaming current state 4 (loaded, not visible)
    {.offset = 0x1EE, .bytes = "\x0F\xB6\x8B\xB9\x00\x00\x00"sv},  // ULevelStreaming target state
    {.offset = 0x1F9, .bytes = "\x83\xE9\x02"sv},  // ULevelStreaming target state 3 means visible
    {.offset = 0x1FE, .bytes = "\x83\xF9\x01"sv},  // ULevelStreaming target state 3 means visible, second part
    {.offset = 0x207, .bytes = "\xC6\x83\xB8\x00\x00\x00\x05"sv},  // ULevelStreaming current state 5 (being made visible)
}};

inline void CheckPatterns(
    const pattern_scan::MainModuleText& text, const uint8_t* hide_map, const uint8_t* update_maps) {
  state.available = false;
  const uint8_t* const rebuild_lighting = pattern_scan::FindUniquePattern(
      text.begin, text.size, lighting_updates::REBUILD_LIGHTING_PATTERN);
  const uint8_t* const lighting_volumes =
      rebuild_lighting != nullptr ? pattern_scan::ResolveCall(text, rebuild_lighting + 0xAFu)
                                  : nullptr;
  const uint8_t* const lighting_world =
      lighting_volumes != nullptr ? pattern_scan::ResolveCall(text, lighting_volumes + 0x7Au)
                                  : nullptr;
  const uint8_t* const streaming_level =
      update_maps != nullptr ? pattern_scan::ResolveCall(text, update_maps + 0x9Du) : nullptr;
  if (hide_map == nullptr || update_maps == nullptr || lighting_volumes == nullptr
      || lighting_world == nullptr || streaming_level == nullptr
      || !pattern_scan::MatchesAll(text, hide_map, HIDE_MAP_CHECKS)
      || !pattern_scan::MatchesAll(text, update_maps, UPDATE_MAPS_CHECKS)
      || !pattern_scan::MatchesAll(text, streaming_level, STREAMING_LEVEL_CHECKS)
      || !pattern_scan::MatchesAll(
             text, lighting_world, lighting_updates::REBUILD_LIGHTING_WORLD_CHECKS)) {
    renodx::utils::log::w(
        "fate-extra lighting_part_first: pattern or field checks do not match; "
        "Add Lighting Part First unavailable.");
    return;
  }
  state.available = true;
}

inline void MoveLightingPartFirst(uint8_t* world) {
  if (!state.available || world == nullptr) return;
  uint8_t* active_level = nullptr;
  std::memcpy(&active_level, world + 0xD0, sizeof(active_level));
  if (active_level != nullptr) return;
  int32_t lock_count = 0;
  std::memcpy(&lock_count, world + 0xB8, sizeof(lock_count));
  if (lock_count != 0) return;
  uint8_t** list = nullptr;
  int32_t count = 0;
  std::memcpy(&list, world + 0x98, sizeof(list));
  std::memcpy(&count, world + 0xA0, sizeof(count));
  if (list == nullptr || count < 2) return;

  uint8_t** levels = nullptr;
  int32_t level_count = 0;
  std::memcpy(&levels, world + 0x138, sizeof(levels));
  std::memcpy(&level_count, world + 0x140, sizeof(level_count));
  if (levels != nullptr) {
    for (int32_t i = 0; i < level_count; ++i) {
      uint8_t* entry = nullptr;
      std::memcpy(&entry, levels + i, sizeof(entry));
      if (entry == nullptr) continue;
      uint8_t flags = 0u;
      std::memcpy(&flags, entry + 0x1F4, sizeof(flags));
      if ((flags & 0x21u) == 0x21u) return;
    }
  }

  int32_t lighting_index = -1;
  uint8_t* lighting_level = nullptr;
  for (int32_t i = count - 1; i >= 0; --i) {
    uint8_t* streaming = nullptr;
    std::memcpy(&streaming, list + i, sizeof(streaming));
    if (streaming == nullptr) continue;
    uint8_t current_state = 0u;
    uint8_t target_state = 0u;
    std::memcpy(&current_state, streaming + 0xB8, sizeof(current_state));
    std::memcpy(&target_state, streaming + 0xB9, sizeof(target_state));
    if ((current_state != 4u && current_state != 5u) || target_state != 3u) continue;
    uint8_t* level = nullptr;
    std::memcpy(&level, streaming + 0x128, sizeof(level));
    if (level == nullptr) continue;
    uint8_t flags = 0u;
    std::memcpy(&flags, level + 0x1F4, sizeof(flags));
    if ((flags & 0x01u) == 0u || (flags & 0x20u) != 0u) continue;
    lighting_index = i;
    lighting_level = level;
    break;
  }
  if (lighting_index < 0 || lighting_index == count - 1) return;

  std::rotate(list + lighting_index, list + lighting_index + 1, list + count);
#ifdef FATE_EXTRA_TRACY
  if (TracyIsConnected) {
    const std::string message =
        std::format("Lighting part moved first: {}", map_part_stats::LevelName(lighting_level));
    TracyMessage(message.data(), message.size());
  }
#endif
}

}  // namespace fate_extra::lighting_part_first
