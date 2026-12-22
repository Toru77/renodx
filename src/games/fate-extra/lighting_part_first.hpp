#pragma once

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#ifdef FATE_EXTRA_TRACY
#include <format>
#include <string>
#include "./tracy_zones.hpp"
#include "./map_part_stats.hpp"
#endif

namespace fate_extra::lighting_part_first {

inline void MoveLightingPartFirst(uint8_t* world) {
  if (world == nullptr) return;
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
